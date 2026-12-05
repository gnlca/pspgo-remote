/* Kernel helper: PSP Go slide state (0x20000000) and HOLD are only reported to kernel-mode callers. */
#include <pspctrl.h>
#include <pspkernel.h>
#include <pspsdk.h>

PSP_MODULE_INFO("NdrtSlideBridge", PSP_MODULE_KERNEL, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();

unsigned int ndrtSlideButtons(void)
{
    int k1 = pspSdkSetK1(0);
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(&pad, 1);
    pspSdkSetK1(k1);
    return pad.Buttons;
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    return 0;
}

int module_stop(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    return 0;
}
