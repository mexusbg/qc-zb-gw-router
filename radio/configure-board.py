"""Apply the QC-ZB-GW's TYZS3 (EFR32MG13P732F512GM48) wiring to generated project headers.

Usage: configure-board.py <project-dir> ncp <hw|sw>
       configure-board.py <project-dir> router
       configure-board.py <project-dir> bootloader

TYZS3 USART0: TX PA0 (LOC 0), RX PA1 (LOC 0). The earlier conversion of this
gateway (parasite85/tuya_tygwzw1_hack) built its NCP with RTS on PA2 (LOC 29)
and CTS on PF4 (LOC 24); whether the QC-ZB-GW routes those two lines to the
WRG1 must be confirmed by continuity before the "hw" image is used. The "sw"
image uses XON/XOFF and needs only TX and RX. The router's command line uses
TX and RX without flow control and leaves PA2 and PF4 unconfigured.
"""

import re
import sys
from pathlib import Path

UART = {
    "SL_IOSTREAM_USART_VCOM_BAUDRATE": "115200",
    "SL_IOSTREAM_USART_VCOM_RX_BUFFER_SIZE": "512",
    "SL_IOSTREAM_USART_VCOM_PERIPHERAL": "USART0",
    "SL_IOSTREAM_USART_VCOM_PERIPHERAL_NO": "0",
    "SL_IOSTREAM_USART_VCOM_TX_PORT": "gpioPortA",
    "SL_IOSTREAM_USART_VCOM_TX_PIN": "0",
    "SL_IOSTREAM_USART_VCOM_TX_LOC": "0",
    "SL_IOSTREAM_USART_VCOM_RX_PORT": "gpioPortA",
    "SL_IOSTREAM_USART_VCOM_RX_PIN": "1",
    "SL_IOSTREAM_USART_VCOM_RX_LOC": "0",
    "SL_IOSTREAM_USART_VCOM_CTS_PORT": "gpioPortF",
    "SL_IOSTREAM_USART_VCOM_CTS_PIN": "4",
    "SL_IOSTREAM_USART_VCOM_CTS_LOC": "24",
    "SL_IOSTREAM_USART_VCOM_RTS_PORT": "gpioPortA",
    "SL_IOSTREAM_USART_VCOM_RTS_PIN": "2",
    "SL_IOSTREAM_USART_VCOM_RTS_LOC": "29",
}

FLOW = {
    "hw": "usartHwFlowControlCtsAndRts",
    "sw": "uartFlowControlSoftware",
    "none": "usartHwFlowControlNone",
}

# The TYZS3 has a 38.4 MHz crystal (visible on the module) and a DC-DC inductor
# (Zephyr's tyzs3 board enables the DC-DC). These match the SDK defaults for the
# part; they are pinned here so an SDK default change cannot slip in.
DEVICE = {
    "sl_device_init_hfxo_config.h": {
        "SL_DEVICE_INIT_HFXO_FREQ": "38400000",
        "SL_DEVICE_INIT_HFXO_CTUNE": "360",
    },
    "sl_device_init_dcdc_config.h": {"SL_DEVICE_INIT_DCDC_ENABLE": "1"},
}

BOOTLOADER = {
    "btl_uart_driver_cfg.h": {
        "SL_SERIAL_UART_BAUD_RATE": "115200",
        "SL_SERIAL_UART_FLOW_CONTROL": "0",
        "SL_SERIAL_UART_PERIPHERAL": "USART0",
        "SL_SERIAL_UART_PERIPHERAL_NO": "0",
        "SL_SERIAL_UART_TX_PORT": "gpioPortA",
        "SL_SERIAL_UART_TX_PIN": "0",
        "SL_SERIAL_UART_RX_PORT": "gpioPortA",
        "SL_SERIAL_UART_RX_PIN": "1",
        "SL_VCOM_ENABLE": "0",
    },
}


# Series 1 route locations the bootloader driver needs but its template omits.
BOOTLOADER_ADDED = {
    "btl_uart_driver_cfg.h": {"SL_SERIAL_UART_TX_LOC": "0", "SL_SERIAL_UART_RX_LOC": "0"},
}


def apply(path, settings, added=None):
    content = path.read_text(encoding="utf-8")
    for name, value in settings.items():
        definition = rf"^[ \t]*(?://[ \t]*)?#define[ \t]+{name}[ \t]+[^\n]*$"
        content, count = re.subn(definition, f"#define {name} {value}", content, flags=re.MULTILINE)
        if count != 1:
            raise ValueError(f"Expected a single {name} definition in {path}, got {count}")
    if added:
        if any(re.search(rf"#define[ \t]+{name}\b", content) for name in added):
            raise ValueError(f"{path} already defines one of {sorted(added)}")
        block = "".join(f"#define {name} {value}\n" for name, value in added.items())
        guard = content.rindex("#endif")
        content = content[:guard] + block + content[guard:]
    for warning in ("IO Stream USART peripheral not configured", "UART peripheral not configured",
                    "Bootloader UART peripheral not configured"):
        content = content.replace(f'#warning "{warning}"\n', "")
    path.write_text(content, encoding="utf-8")


def configure(project_dir, kind, flow=None):
    config = project_dir / "config"
    if kind in ("ncp", "router"):
        if kind == "router":
            flow = "none"
        apply(config / "sl_iostream_usart_vcom_config.h",
              {**UART, "SL_IOSTREAM_USART_VCOM_FLOW_CONTROL_TYPE": FLOW[flow]})
        for header, settings in DEVICE.items():
            apply(config / header, settings)
    elif kind == "bootloader":
        for header, settings in BOOTLOADER.items():
            apply(config / header, settings, BOOTLOADER_ADDED.get(header))
    else:
        raise SystemExit(f"Unknown project kind {kind}")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    configure(Path(sys.argv[1]), sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
