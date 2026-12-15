#include "../Window.h"
#include "../Platform.h"
#include "../Input.h"
#include "../Event.h"
#include "../Graphics.h"
#include "../String_.h"
#include "../Funcs.h"
#include "../Bitmap.h"
#include "../Errors.h"
#include "../ExtMath.h"
#include "../Logger.h"
#include "../Options.h"
#include "../VirtualKeyboard.h"
#include <VideoOut.h>
#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <stdint.h>
#include <string.h>

struct _DisplayData DisplayInfo;
struct cc_window WindowInfo;

void Window_PreInit(void) {
	Platform_LogConst("initing 1..");
}

/* Physical output matches the working OpenOrbis graphics sample.
 * Render at half resolution to reduce software rasterisation cost. */
#define PS4_OUT_W 1920
#define PS4_OUT_H 1080
#define PS4_RENDER_W 960
#define PS4_RENDER_H 540
#define PS4_FRAME_BYTES (PS4_OUT_W * PS4_OUT_H * 4)
static int video = -1, videoReady, backIndex;
static int64_t frameID = 1, pendingFlip;
static off_t videoOffset;
static size_t videoSize;
static void* videoMemory;
static void* videoBuffers[2];
static int pad = -1;

static int WaitFlip(void) {
    OrbisVideoOutFlipStatus status;
    int i;
    if (!pendingFlip) return 1;
    for (i = 0; i < 250; i++) {
        if (sceVideoOutGetFlipStatus(video, &status) < 0) return 0;
        if (status.flipArg == pendingFlip) { pendingFlip = 0; return 1; }
        sceKernelUsleep(1000);
    }
    return 0;
}

static void Present(void) {
    if (sceVideoOutSubmitFlip(video, backIndex, ORBIS_VIDEO_OUT_FLIP_VSYNC, frameID) < 0) {
        Platform_LogConst("PS4: submit flip failed"); return;
    }
    pendingFlip = frameID++;
    backIndex ^= 1;
}

static void InitVideo(void) {
    OrbisVideoOutBufferAttribute attr;
    int i;
    video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
    if (video < 0) { Platform_LogConst("PS4: video open failed"); return; }
    videoSize = (2 * PS4_FRAME_BYTES + 0x1fffff) & ~(size_t)0x1fffff;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), videoSize, 0x200000, 3, &videoOffset) < 0) {
        Platform_LogConst("PS4: direct allocation failed"); return;
    }
    if (sceKernelMapDirectMemory(&videoMemory, videoSize, 0x33, 0, videoOffset, 0x200000) < 0) {
        sceKernelReleaseDirectMemory(videoOffset, videoSize); videoMemory = NULL;
        Platform_LogConst("PS4: direct map failed"); return;
    }
    videoBuffers[0] = videoMemory;
    videoBuffers[1] = (char*)videoMemory + PS4_FRAME_BYTES;
    memset(&attr, 0, sizeof(attr));
    sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, PS4_OUT_W, PS4_OUT_H, PS4_OUT_W);
    if (sceVideoOutRegisterBuffers(video, 0, videoBuffers, 2, &attr) < 0) {
        Platform_LogConst("PS4: register buffers failed"); return;
    }
    sceVideoOutSetFlipRate(video, 0);
    videoReady = 1;
    /* Visible startup marker: dark blue until the first client frame. */
    for (i = 0; i < PS4_OUT_W * PS4_OUT_H; i++) ((uint32_t*)videoBuffers[0])[i] = 0xFF16365C;
    Present();
    Platform_LogConst("PS4: video ready");
}

void Window_Init(void) {
    InitVideo();
    DisplayInfo.Width = Window_Main.Width = PS4_RENDER_W;
    DisplayInfo.Height = Window_Main.Height = PS4_RENDER_H;
    DisplayInfo.ScaleX = DisplayInfo.ScaleY = 1;
    Window_Main.Focused = Window_Main.Exists = true;
    Window_Main.UIScaleX = DEFAULT_UI_SCALE_X;
    Window_Main.UIScaleY = DEFAULT_UI_SCALE_Y;
    DisplayInfo.ContentOffsetX = DisplayInfo.ContentOffsetY = 20;
    Window_Main.SoftKeyboard = SOFT_KEYBOARD_VIRTUAL;
}

/* Display allocation lives for the process lifetime, including launcher/game transitions. */
void Window_Free(void) { }

void Window_Create2D(int width, int height) { 
	Window_Main.Is3D = false;
}

void Window_Create3D(int width, int height) { 
	Window_Main.Is3D = true;
}

void Window_Destroy(void) { }

void Window_SetTitle(const cc_string* title) { }
void Clipboard_GetText(cc_string* value) { } // TODO sceClipboardGetText
void Clipboard_SetText(const cc_string* value) { } // TODO sceClipboardSetText

int Window_GetWindowState(void) { return WINDOW_STATE_FULLSCREEN; }
cc_result Window_EnterFullscreen(void) { return 0; }
cc_result Window_ExitFullscreen(void)  { return 0; }
int Window_IsObscured(void)            { return 0; }

void Window_Show(void) { }
void Window_SetSize(int width, int height) { }

void Window_RequestClose(void) {
	Event_RaiseVoid(&WindowEvents.Closing);
}


/*########################################################################################################################*
*----------------------------------------------------Input processing-----------------------------------------------------*
*#########################################################################################################################*/
void Window_ProcessEvents(float delta) {
}

void Cursor_SetPosition(int x, int y) { } // Makes no sense for PS Vita

void Window_EnableRawMouse(void)  { Input.RawMode = true; }
void Window_UpdateRawMouse(void)  {  }
void Window_DisableRawMouse(void) { Input.RawMode = false; }


/*########################################################################################################################*
*-------------------------------------------------------Gamepads----------------------------------------------------------*
*#########################################################################################################################*/
void Gamepads_PreInit(void) { }
void Gamepads_Init(void) {
    OrbisUserServiceInitializeParams param = { 0 };
    int userID = -1;
    param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    sceUserServiceInitialize(&param);
    if (sceUserServiceGetInitialUser(&userID) < 0) return;
    scePadInit();
    pad = scePadOpen(userID, 0, 0, NULL);
    if (pad >= 0) Gamepad_Connect(1, PadBind_Defaults);
}

/* DualShock 4 axes are unsigned bytes, centred at 128. */
static float PS4_StickAxis(int value) {
    int v = value - 128;
    const int deadzone = 16;
    if (v > deadzone) return (v - deadzone) / 111.0f;
    if (v < -deadzone) return (v + deadzone) / 112.0f;
    return 0.0f;
}

void Gamepads_Process(float delta) {
    OrbisPadData data;
    int port, i, valid;
    static const struct { unsigned mask; int key; } buttons[] = {
        { ORBIS_PAD_BUTTON_CROSS, CCPAD_1 }, { ORBIS_PAD_BUTTON_CIRCLE, CCPAD_2 },
        { ORBIS_PAD_BUTTON_SQUARE, CCPAD_3 }, { ORBIS_PAD_BUTTON_TRIANGLE, CCPAD_4 },
        { ORBIS_PAD_BUTTON_L1, CCPAD_L }, { ORBIS_PAD_BUTTON_R1, CCPAD_R },
        { ORBIS_PAD_BUTTON_L2, CCPAD_ZL }, { ORBIS_PAD_BUTTON_R2, CCPAD_ZR },
        { ORBIS_PAD_BUTTON_UP, CCPAD_UP }, { ORBIS_PAD_BUTTON_DOWN, CCPAD_DOWN },
        { ORBIS_PAD_BUTTON_LEFT, CCPAD_LEFT }, { ORBIS_PAD_BUTTON_RIGHT, CCPAD_RIGHT },
        { ORBIS_PAD_BUTTON_OPTIONS, CCPAD_START }, { ORBIS_PAD_BUTTON_TOUCH_PAD, CCPAD_SELECT },
        { ORBIS_PAD_BUTTON_L3, CCPAD_LSTICK }, { ORBIS_PAD_BUTTON_R3, CCPAD_RSTICK }
    };
    if (pad < 0) return;
    memset(&data, 0, sizeof(data));
    valid = scePadReadState(pad, &data) >= 0;
    if (!valid) data.buttons = 0;
    port = Gamepad_Connect(1, PadBind_Defaults);
    for (i = 0; i < sizeof(buttons)/sizeof(buttons[0]); i++)
        Gamepad_SetButton(port, buttons[i].key, !!(data.buttons & buttons[i].mask));
    Gamepad_SetAxis(port, PAD_AXIS_LEFT,
        valid ? PS4_StickAxis(data.leftStick.x) : 0.0f,
        valid ? -PS4_StickAxis(data.leftStick.y) : 0.0f, delta);
    Gamepad_SetAxis(port, PAD_AXIS_RIGHT,
        valid ? PS4_StickAxis(data.rightStick.x) : 0.0f,
        valid ? -PS4_StickAxis(data.rightStick.y) : 0.0f, delta);
}


/*########################################################################################################################*
*------------------------------------------------------Framebuffer--------------------------------------------------------*
*#########################################################################################################################*/
void Window_AllocFramebuffer(struct Bitmap* bmp, int width, int height) {
	bmp->scan0  = Mem_Alloc(width * height, 4, "bitmap");
	bmp->width  = width;
	bmp->height = height;
}

void Window_DrawFramebuffer(Rect2D r, struct Bitmap* bmp) {
	uint32_t* dst;
    int x, y;
    if (!videoReady || !bmp->scan0 || bmp->width <= 0 || bmp->height <= 0 || !WaitFlip()) return;
    dst = (uint32_t*)videoBuffers[backIndex];
    /* Full-frame copy is intentional: alternating buffers must not retain stale dirty rectangles. */
    if (bmp->width == PS4_RENDER_W && bmp->height == PS4_RENDER_H) {
        for (y = 0; y < PS4_RENDER_H; y++) {
            const BitmapCol* src = bmp->scan0 + y * bmp->width;
            uint32_t* row = dst + y * 2 * PS4_OUT_W;
            for (x = 0; x < PS4_RENDER_W; x++) {
                uint32_t c = 0xFF000000U | ((uint32_t)BitmapCol_R(src[x]) << 16) | ((uint32_t)BitmapCol_G(src[x]) << 8) | BitmapCol_B(src[x]);
                row[x*2] = row[x*2+1] = c;
            }
            memcpy(row + PS4_OUT_W, row, PS4_OUT_W * 4);
        }
    } else {
        for (y = 0; y < PS4_OUT_H; y++) {
            const BitmapCol* src = bmp->scan0 + (y * bmp->height / PS4_OUT_H) * bmp->width;
            for (x = 0; x < PS4_OUT_W; x++) {
                BitmapCol c = src[x * bmp->width / PS4_OUT_W];
                *dst++ = 0xFF000000U | ((uint32_t)BitmapCol_R(c) << 16) | ((uint32_t)BitmapCol_G(c) << 8) | BitmapCol_B(c);
            }
        }
    }
    Present();
}

void Window_FreeFramebuffer(struct Bitmap* bmp) {
	Mem_Free(bmp->scan0);
}


/*########################################################################################################################*
*------------------------------------------------------Soft keyboard------------------------------------------------------*
*#########################################################################################################################*/
void OnscreenKeyboard_Open(struct OpenKeyboardArgs* args) {
	if (Input.Sources & INPUT_SOURCE_NORMAL) return;

	VirtualKeyboard_Open(args);
}

void OnscreenKeyboard_SetText(const cc_string* text) {
	VirtualKeyboard_SetText(text);
}

void OnscreenKeyboard_Close(void) {
	VirtualKeyboard_Close();
}


/*########################################################################################################################*
*-------------------------------------------------------Misc/Other--------------------------------------------------------*
*#########################################################################################################################*/
void Window_ShowDialog(const char* title, const char* msg) {
	/* TODO implement */
	Platform_LogConst(title);
	Platform_LogConst(msg);
}

cc_result Window_OpenFileDialog(const struct OpenFileDialogArgs* args) {
	return ERR_NOT_SUPPORTED;
}

cc_result Window_SaveFileDialog(const struct SaveFileDialogArgs* args) {
	return ERR_NOT_SUPPORTED;
}
