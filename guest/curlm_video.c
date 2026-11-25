/* curlm_video.c: replaces doomgeneric's i_video.c.
 *
 * DOOM draws into its 320x200 8-bit buffer, which lives at the fixed
 * address CURLM_FB_BASE. The palette (with gamma applied) is kept as
 * 768 RGB bytes at CURLM_PAL_BASE. No conversion to 32-bit colour: the
 * frame-ready instruction hands over exactly these two blocks. */
#include <limits.h>
#include <stdint.h>
#include <string.h>

#include "curlm.h"
#include "doomgeneric.h"
#include "doomtype.h"
#include "i_video.h"
#include "v_video.h"
#include "tables.h"

byte *I_VideoBuffer = NULL;
boolean screensaver_mode = false;
boolean screenvisible;
float mouse_acceleration = 2.0;
int mouse_threshold = 10;
int usegamma = 0;
int usemouse = 0;

#define PAL ((byte *)CURLM_PAL_BASE)

void I_GetEvent(void);

void I_InitGraphics(void)
{
    extern void I_InitInput(void);
    I_VideoBuffer = (byte *)CURLM_FB_BASE;
    screenvisible = true;
    I_InitInput();
}

void I_ShutdownGraphics(void) {}
void I_StartFrame(void) {}
void I_StartTic(void) { I_GetEvent(); }
void I_UpdateNoBlit(void) {}
void I_FinishUpdate(void) { DG_DrawFrame(); }

void I_ReadScreen(byte *scr) { memcpy(scr, I_VideoBuffer, SCREENWIDTH * SCREENHEIGHT); }

void I_SetPalette(byte *palette)
{
    for (int i = 0; i < 768; ++i)
        PAL[i] = gammatable[usegamma][palette[i]];
}

int I_GetPaletteIndex(int r, int g, int b)
{
    int best = 0, best_diff = INT_MAX;
    for (int i = 0; i < 256; ++i) {
        int dr = r - PAL[3 * i], dg = g - PAL[3 * i + 1], db = b - PAL[3 * i + 2];
        int diff = dr * dr + dg * dg + db * db;
        if (diff < best_diff) {
            best = i;
            best_diff = diff;
        }
        if (diff == 0)
            break;
    }
    return best;
}

void I_BeginRead(void) {}
void I_EndRead(void) {}
void I_SetWindowTitle(char *title) { DG_SetWindowTitle(title); }
void I_GraphicsCheckCommandLine(void) {}
void I_SetGrabMouseCallback(grabmouse_callback_t func) { (void)func; }
void I_EnableLoadingDisk(void) {}
void I_BindVideoVariables(void) {}
void I_DisplayFPSDots(boolean dots_on) { (void)dots_on; }
void I_CheckIsScreensaver(void) {}
