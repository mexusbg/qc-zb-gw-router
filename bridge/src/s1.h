/* Learn the board's S1 input by observation only. Do not change pin mux,
 * pulls, direction or output values. Three separate short pulls to ground
 * in a user-initiated test, then explicit confirmation, are mandatory. */
static volatile unsigned learn_ticks, candidate, enabled_pin, reset_request;
static unsigned stable[3], released[3], edges[3], once[3], twice[3], thrice[3];
static unsigned prev_samples[3], last_samples[3], held, armed;
static void sample_button(uint32_t *ports){
    if(learn_ticks){
        unsigned left=learn_ticks;
        unsigned found=0;
        for(unsigned i=0;i<3;i++){
            unsigned s=ports[i];
            if(left==150){
                stable[i]=released[i]=prev_samples[i]=last_samples[i]=s;
                once[i]=twice[i]=thrice[i]=edges[i]=0;
            }
            if(left>=140)stable[i]&=s;
            if(left<140){
                unsigned low=~s & ~last_samples[i] & stable[i] & released[i];
                unsigned high=s & last_samples[i] & ~released[i];
                released[i]=(released[i]&~low)|high;
                edges[i]|=thrice[i]&low;
                thrice[i]|=twice[i]&low;
                twice[i]|=once[i]&low;
                once[i]|=low;
            }
            prev_samples[i]=last_samples[i];
            last_samples[i]=s;
            if(left==1){
                unsigned bits=thrice[i]&~edges[i]&released[i]&s;
                if(bits)found=(found||(bits&(bits-1)))?255:(i*32+__builtin_ctz(bits)+1);
            }
        }
        if(left==1)candidate=found>96?0:found;
        learn_ticks=left-1;
        armed=held=0;
        return;
    }
    unsigned pin=enabled_pin;
    if(!pin || pin>96 || updating || setup_active){armed=held=0;return;}
    if(ports[(pin-1)/32]&(1u<<((pin-1)%32))){
        if(armed>=10&&held>=100&&held<200)reset_request=1;
        held=0;
        if(armed<10)armed++;
    }else if(armed==10 && held<201)held++;
}
