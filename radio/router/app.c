/*
 * QC-ZB-GW TYZS3 Zigbee router application.
 *
 * The rest of the project is the Gecko SDK's ZigbeeMinimal sample (see
 * tyzs3-router.slcp). The board gives the radio no button and no LED, so the
 * router commissions itself: while it has no network it runs Zigbee 3.0
 * network steering (all channels, default Trust Center link key) again and
 * again, until a network that has joining open takes it in. Once joined, the
 * stack keeps the network in NVM3 and resumes it after a power cut without
 * joining again.
 */

#include "app/framework/include/af.h"
#include "network-steering.h"
#include "btl_interface.h"
#include "sl_cli.h"
#include "em_wdog.h"
#include "sl_iostream.h"
#include "sl_sleeptimer.h"
#include "em_rmu.h"
#include "nvm3_default.h"
#include "app/framework/util/common.h"
#include "app/framework/util/util.h"

#define JOIN_FIRST_CHECK_MS   5000
#define JOIN_JOINED_CHECK_MS  10000
/* Wait between join attempts: 10 s, 20 s, then 30 s for as long as it takes. */
static const uint8_t join_retry_s[] = { 10, 20, 30 };
/* Checks in a row that may find an attempt still running before it is dropped. */
#define JOIN_STUCK_CHECKS     10

static sl_zigbee_event_t join_event;
static sl_zigbee_event_t heartbeat_event;
// Battery-free board. Keep the application tick alive during idle scans.
// The SDK feeds WDOG0 on that tick. A blocked main loop must still reset.
static volatile uint32_t heartbeat_count;
static volatile uint32_t warning_count;
static volatile uint32_t scan_count;
static volatile uint8_t last_scan_status;
static volatile uint8_t last_beacons;
static volatile uint8_t last_attempts;
static volatile uint8_t network_state;
static uint32_t reset_flags;
static bool identifying;
static uint8_t previous_state = 0xff;
// User-domain NVM3 object, separate from the stack's network tokens.
#define SETTINGS_KEY 0x5144u
#define TYZS3_MAX_DBM 19
// Settings format 4 is unchanged. Keep r4 preferences and the 10 dBm default.
typedef struct { uint8_t magic, version, led, power; } Settings;
static Settings prefs = {0x51, 4, 1, 10};
static int8_t wifi_dbm = -128;
static uint32_t wifi_seen;
static uint32_t seconds_up(void)
{
  return sl_sleeptimer_get_tick_count64() / sl_sleeptimer_get_timer_frequency();
}

void bridge_signal_command(sl_cli_command_arg_t *args)
{
  uint8_t value = sl_cli_get_argument_uint8(args, 0);
  wifi_dbm = value && value < 128 ? -(int)value : -128;
  wifi_seen = seconds_up();
}

/* rev=4 identifies the UART protocol expected by WRG1 q3. */
static void report_health(void)
{
  BootloaderInformation_t b;
  bootloader_getInfo(&b);
  uint32_t up = sl_sleeptimer_get_tick_count64() / sl_sleeptimer_get_timer_frequency();
  sl_iostream_printf(SL_IOSTREAM_STDOUT,
    "\r\nQCR3 joined=%u identify=%u up=%lu net=%u ch=%u dbm=%d neighbors=%u children=%u scans=%lu last=%u beacons=%u attempts=%u warnings=%lu reset_flags=%lu loader=%u rev=4 led=%u wifi=%d fw=r5\r\n",
    (unsigned)(emberAfNetworkState() == EMBER_JOINED_NETWORK), (unsigned)identifying,
    (unsigned long)up, (unsigned)emberAfNetworkState(), (unsigned)emberGetRadioChannel(),
    (int)emberGetRadioPower(), (unsigned)emberNeighborCount(), (unsigned)emberChildCount(),
    (unsigned long)scan_count, (unsigned)last_scan_status, (unsigned)last_beacons,
    (unsigned)last_attempts, (unsigned long)warning_count, (unsigned long)reset_flags,
    (unsigned)(b.type == SL_BOOTLOADER && (b.capabilities & BOOTLOADER_CAPABILITY_COMMUNICATION)),
    (unsigned)prefs.led, up - wifi_seen < 35 ? (int)wifi_dbm : -128);
}

// Keep the existing Basic endpoint so already paired hubs need no new interview.
// Only handle private, unicast requests from the coordinator. Let the framework
// handle the standard Basic and Identify attributes, including swBuildId.
static void put_attr(uint16_t id)
{
  uint32_t up = seconds_up();
  emberAfPutInt16uInResp(id);
  if (id < 0x5100 || id > 0x5108) {
    emberAfPutInt8uInResp(0x86);
    return;
  }
  emberAfPutInt8uInResp(0);
  static const uint8_t types[] = {0x23,0x20,0x20,0x23,0x28,0x10,0x28,0x20,0x42};
  emberAfPutInt8uInResp(types[id-0x5100]);
  switch (id) {
    case 0x5100: emberAfPutInt32uInResp(up); break;
    case 0x5101: emberAfPutInt8uInResp(emberNeighborCount()); break;
    case 0x5102: emberAfPutInt8uInResp(emberChildCount()); break;
    case 0x5103: emberAfPutInt32uInResp(warning_count); break;
    case 0x5104: emberAfPutInt8uInResp(emberGetRadioPower()); break;
    case 0x5105: emberAfPutInt8uInResp(prefs.led); break;
    case 0x5106: emberAfPutInt8uInResp(up - wifi_seen < 35 ? wifi_dbm : -128); break;
    case 0x5107: emberAfPutInt8uInResp(emberGetRadioChannel()); break;
    case 0x5108:
      for (const char *p = "\0107.5.2-r5"; *p; ++p) emberAfPutInt8uInResp(*p);
      break;
  }
}

// Ember may round an unsupported level up. Never persist an unexpected level.
static bool apply_power(uint8_t requested)
{
  int8_t old = emberGetRadioPower();
  if (requested > TYZS3_MAX_DBM) return false;
  if (requested == old) return true;
  if (emberSetRadioPower((int8_t)requested) != EMBER_SUCCESS) return false;
  if (emberGetRadioPower() == requested) return true;
  emberSetRadioPower(old);
  return false;
}

static uint8_t change_setting(uint16_t id, uint8_t type, uint8_t value)
{
  Settings updated = prefs;
  int8_t old = emberGetRadioPower();
  if (id == 0x5104) {
    if (type != 0x28 || value > TYZS3_MAX_DBM) return 0x87;
    if (!apply_power(value)) return 1;
    updated.power = value;
  } else if (id == 0x5105) {
    if (type != 0x10 || value > 1) return 0x87;
    updated.led = value;
  } else return 0x88;
  if (updated.led != prefs.led || updated.power != prefs.power) {
    if (nvm3_writeData(nvm3_defaultHandle, SETTINGS_KEY, &updated, sizeof(updated)) != ECODE_NVM3_OK) {
      if (id == 0x5104) emberSetRadioPower(old);
      return 1;
    }
    prefs = updated;
  }
  report_health();
  return 0;
}

bool emberAfPreCommandReceivedCallback(EmberAfClusterCommand *cmd)
{
  if (cmd->interPanHeader || cmd->source != 0 || cmd->type != EMBER_INCOMING_UNICAST
      || cmd->apsFrame->destinationEndpoint != 1 || cmd->apsFrame->clusterId != 0
      || cmd->apsFrame->profileId != 0x0104 || cmd->clusterSpecific || cmd->mfgSpecific
      || cmd->direction != ZCL_DIRECTION_CLIENT_TO_SERVER
      || cmd->bufLen < cmd->payloadStartIndex + 2) return false;
  const uint8_t *p = cmd->buffer + cmd->payloadStartIndex;
  unsigned len = cmd->bufLen - cmd->payloadStartIndex;
  if (p[1] != 0x51 || (cmd->commandId != 0 && cmd->commandId != 2)) return false;
  appResponseLength = 0;
  emberAfPutInt8uInResp(0x18);
  emberAfPutInt8uInResp(cmd->seqNum);
  if (cmd->commandId == 0) {
    if ((len & 1) || len > 18) return false;
    emberAfPutInt8uInResp(1);
    for (unsigned i=0; i<len; i+=2) put_attr(p[i] | (p[i+1]<<8));
  } else {
    uint16_t id = p[0] | (p[1]<<8);
    uint8_t status = len == 4 ? change_setting(id,p[2],p[3]) : 0x80;
    emberAfPutInt8uInResp(4);
    emberAfPutInt8uInResp(status);
    if (status) emberAfPutInt16uInResp(id);
  }
  emberAfSendResponse();
  return true;
}

void emberAfPluginIdentifyStartFeedbackCallback(uint8_t endpoint, uint16_t seconds)
{
  (void)endpoint;
  identifying = seconds != 0;
  report_health();
}

void emberAfPluginIdentifyStopFeedbackCallback(uint8_t endpoint)
{
  (void)endpoint;
  identifying = false;
  report_health();
}

// Override the weak startup vector. Never feed the watchdog from an ISR.
void WDOG0_IRQHandler(void)
{
  WDOGn_IntClear(WDOG0, WDOGn_IntGet(WDOG0));
  warning_count++;
}

static void heartbeat_handler(sl_zigbee_event_t *event)
{
  heartbeat_count++;
  network_state = emberAfNetworkState();
  if (previous_state != network_state && network_state == EMBER_JOINED_NETWORK
      && !apply_power(prefs.power)) sl_zigbee_app_debug_println("TX power restore failed");
  if (previous_state != network_state || heartbeat_count % 10 == 0) {
    previous_state = network_state;
    report_health();
  }
  sl_zigbee_event_set_delay_ms(event, 500);
}
static uint8_t join_retry;
static uint8_t join_busy_checks;

static void join_event_handler(sl_zigbee_event_t *event)
{
  EmberNetworkStatus state = emberAfNetworkState();
  uint32_t delay_ms;

  if (state == EMBER_JOINED_NETWORK) {
    join_retry = 0;
    join_busy_checks = 0;
    delay_ms = JOIN_JOINED_CHECK_MS;
  } else {
    if (state == EMBER_NO_NETWORK) {
      /*
       * Never call this on a joined node: there it opens the network for
       * joining instead. While an attempt is running it returns an error and
       * changes nothing.
       */
      if (emberAfPluginNetworkSteeringStart() == EMBER_SUCCESS) {
        join_busy_checks = 0;
      } else if (++join_busy_checks >= JOIN_STUCK_CHECKS) {
        /* A failed scan leaves the plugin "in progress" for good: start over. */
        sl_zigbee_app_debug_println("Join attempt stuck, stopping it");
        emberAfPluginNetworkSteeringStop();
        join_busy_checks = 0;
      }
    }
    delay_ms = join_retry_s[join_retry] * 1000UL;
    if (join_retry < COUNTOF(join_retry_s) - 1) {
      join_retry++;
    }
  }
  sl_zigbee_event_set_delay_ms(&join_event, delay_ms);
}

/* Application init: runs once, before the first main loop pass. */
void emberAfMainInitCallback(void)
{
  reset_flags = RMU_ResetCauseGet();
  Settings saved;
  if (nvm3_readData(nvm3_defaultHandle, SETTINGS_KEY, &saved, sizeof(saved)) == ECODE_NVM3_OK
      && saved.magic == prefs.magic && saved.version == prefs.version
      && saved.led <= 1 && saved.power <= TYZS3_MAX_DBM) prefs = saved;
  sl_zigbee_event_init(&heartbeat_event, heartbeat_handler);
  sl_zigbee_event_set_delay_ms(&heartbeat_event, 500);
  sl_zigbee_app_debug_println("QC-ZB-GW TYZS3 router");
  sl_zigbee_event_init(&join_event, join_event_handler);
  /* The stack restores a stored network first; look only after that. */
  sl_zigbee_event_set_delay_ms(&join_event, JOIN_FIRST_CHECK_MS);
}

/* Network steering finished: joined (EMBER_SUCCESS) or gave up for this attempt. */
void emberAfPluginNetworkSteeringCompleteCallback(EmberStatus status,
                                                  uint8_t totalBeacons,
                                                  uint8_t joinAttempts,
                                                  uint8_t finalState)
{
  scan_count++;
  last_scan_status = status;
  last_beacons = totalBeacons;
  last_attempts = joinAttempts;
  sl_zigbee_app_debug_println("Join attempt done: 0x%02X (beacons %d, tries %d)",
                              status, totalBeacons, joinAttempts);
}

/*
 * CLI "bootloader reboot" (declared in tyzs3-router.slcp): restart into the
 * Gecko UART bootloader, which then waits for an XMODEM upload on this UART.
 */
void bootloader_reboot_command(sl_cli_command_arg_t *arguments)
{
  BootloaderInformation_t info;

  (void)arguments;
  bootloader_getInfo(&info);
  if (info.type != SL_BOOTLOADER
      || (info.capabilities & BOOTLOADER_CAPABILITY_COMMUNICATION) == 0) {
    sl_zigbee_app_debug_println("No Gecko UART bootloader on this chip");
    return;
  }
  bootloader_rebootAndInstall();
}

/* Application framework equivalent of emberRadioNeedsCalibratingHandler. */
void emberAfRadioNeedsCalibratingCallback(void)
{
  sl_mac_calibrate_current_channel();
}
