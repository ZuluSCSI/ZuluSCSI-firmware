/**
 * Copyright (c) 2025 Guy Taylor
 *
 * ZuluSCSI™ firmware is licensed under the GPL version 3 or any later version.
 *
 * https://www.gnu.org/licenses/gpl-3.0.html
 * ----
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

#if defined(CONTROL_BOARD)

#include "ScreenSaver.h"

#include <Adafruit_SSD1306.h>

#include "ZuluSCSI_settings.h"
#include "Screen.h"
#include "SystemMode.h"
#include "ZuluSCSI_log.h"

#include "Vec2D.h"

extern Adafruit_SSD1306 *g_display;
extern Screen *g_activeScreen;
extern void enableScreen(bool state);
extern SYSTEM_MODE g_systemMode;

// Screen saver
bool screenSaverEnabled = false;
long screenSaverStartTime = -1;
bool screenSaverTimerStarted = false;
bool g_screenSaverActive  = false;
bool g_userInputDetected = false;
int currentSelection;

long nextScreenSaverChange;
int scrX = 5;
int scrY = 5;
bool dirX = true;
bool dirY = true;

#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS

#ifdef ENABLE_LIGHTSPEED_SCREEN_SAVERS
#define MAX_OBJECT_MANY 32
#else
#define MAX_OBJECT_MANY 8
#endif

#define MAX_OBJECT_FEW 8

uint8_t sT[MAX_OBJECT_MANY];  // Icon Type
uint8_t size[MAX_OBJECT_MANY]; // start size
bool sA[MAX_OBJECT_MANY]; // Active?
Vec2D vectors[MAX_OBJECT_MANY]; // direction
Vec2D points[MAX_OBJECT_MANY]; // position

#endif // ENABLE_HIGHER_LOAD_SCREEN_SAVERS

// Random picks any style but random itself
#define TOTAL_SCREEN_SAVER (SCREENSAVER_STYLE_COUNT - 1)

// SCREENSAVER_BOUNCING_IMAGE: the name in double size text, a window of it at a time that moves
// along the name a pixel each frame, round in a loop
#define IMAGE_TEXT_SIZE 2
#define IMAGE_CHAR_W (6 * IMAGE_TEXT_SIZE)
#define IMAGE_CHAR_H (8 * IMAGE_TEXT_SIZE)
#define IMAGE_WINDOW_CHARS 7
#define IMAGE_LOOP_GAP 3          // blank characters between the end of the name and its start
#define IMAGE_FRAME_MS 40
#define IMAGE_BOUNCE_FRAMES 5     // a pixel of bounce every 200 ms, as fast as the bouncing logo

// The device whose image bounces, -1 for the logo
static int s_saverDevice = -1;
static int s_imagePixel = 0;
static int s_imageFrame = 0;


const uint8_t *GetIconByIndex(int index)
{
    switch(index)
    {
        case 0:
            return icon_cd;

        case 1:
            return icon_floppy;

        case 2:
            return icon_removable;

        case 3:
            return icon_fixed;

        case 4:
            return icon_mo;

        case 5:
            return icon_network;

        case 6:
            return icon_tape;

        case 7:
            return icon_zip;
        
        case 8:
            return icon_rom;

        case 9:
            return icon_sd;

        case 10:
            return icon_nosd;

    }
    return icon_cd;
}

// The device of the screen the saver started on, or -1 on the SCSI map and the other screens
static int screenSaverDevice()
{
    if (g_activeScreen == NULL)
    {
        return -1;
    }
    switch (g_activeScreen->screenType())
    {
        case SCREEN_INFO:
        case SCREEN_INFO_PAGE1:
        case SCREEN_INFO_PAGE2:
        case SCREEN_INFO_PAGE3:
        case SCREEN_INFO_PAGE4:
        case SCREEN_BROWSE:
        case SCREEN_BROWSE_FLAT:
        {
            int id = g_activeScreen->getOriginalIndex();
            if (id >= 0 && id < S2S_MAX_TARGETS && g_devices[id].Active)
            {
                return id;
            }
            break;
        }
        default:
            break;
    }
    return -1;
}

static void drawBouncingLogo(int width, int height)
{
    const int maxX = width - 66;
    const int maxY = height - 34;
    scrX += dirX?1:-1;
    scrY += dirY?1:-1;
    if (scrX > maxX  || scrX<1)
    {
        dirX = !dirX;
    }
    if (scrY > maxY  || scrY<1)
    {
        dirY = !dirY;
    }
    if (maxY < 1)
    {
        // The logo fills the height of a 128x32 display, only bounce sideways
        scrY = 0;
    }
    g_display->drawBitmap(scrX,scrY, icon_zuluscsi_mini,64,31 , WHITE);
}

static void drawBouncingImage(int width, int height)
{
    DeviceMap &map = g_devices[s_saverDevice];
    const char *name = map.LoadedObject[0] != '\0' ? map.LoadedObject : "(no image)";
    int len = strlen(name);
    bool moves = len > IMAGE_WINDOW_CHARS;

    // Without the last character's blank column
    int windowW = (moves ? IMAGE_WINDOW_CHARS : len) * IMAGE_CHAR_W - IMAGE_TEXT_SIZE;
    int maxX = width - windowW;
    int maxY = height - IMAGE_CHAR_H;

    if (++s_imageFrame >= IMAGE_BOUNCE_FRAMES)
    {
        s_imageFrame = 0;
        scrX += dirX ? 1 : -1;
        scrY += dirY ? 1 : -1;
    }
    if (scrX >= maxX)
    {
        scrX = maxX;
        dirX = false;
    }
    else if (scrX <= 0)
    {
        scrX = 0;
        dirX = true;
    }
    if (scrY >= maxY)
    {
        scrY = maxY;
        dirY = false;
    }
    else if (scrY <= 0)
    {
        scrY = 0;
        dirY = true;
    }

    char text[IMAGE_WINDOW_CHARS + 2];
    int shift = 0;
    if (moves)
    {
        // One character more than the window, as two are partly in it while it moves along
        int period = len + IMAGE_LOOP_GAP;
        s_imagePixel = (s_imagePixel + 1) % (period * IMAGE_CHAR_W);
        int first = s_imagePixel / IMAGE_CHAR_W;
        shift = s_imagePixel % IMAGE_CHAR_W;
        for (int i = 0; i <= IMAGE_WINDOW_CHARS; i++)
        {
            int pos = (first + i) % period;
            text[i] = pos < len ? name[pos] : ' ';
        }
        text[IMAGE_WINDOW_CHARS + 1] = '\0';
    }
    else
    {
        strcpy(text, name);
    }

    g_display->setTextSize(IMAGE_TEXT_SIZE);
    g_display->setTextColor(WHITE);
    g_display->setCursor(scrX - shift, scrY);
    g_display->print(text);
    g_display->setTextSize(1);

    if (moves)
    {
        // Only the window shows
        g_display->fillRect(scrX - IMAGE_CHAR_W, scrY, IMAGE_CHAR_W, IMAGE_CHAR_H, BLACK);
        g_display->fillRect(scrX + windowW, scrY, IMAGE_CHAR_W + 1, IMAGE_CHAR_H, BLACK);
    }
}

void drawScreenSaver()
{
    if (millis() > nextScreenSaverChange)
    {
        // 128x64 or 128x32
        const int width = g_display->width();
        const int height = g_display->height();

        if (currentSelection != SCREENSAVER_BLANK) // i.e. not blank
        {
            g_display->clearDisplay();

            switch(currentSelection)
            {
                case SCREENSAVER_RANDOM_DVDSTYLE_LOGO:
                {
                    scrX = random(width - 64);
                    scrY = random(height - 31);
                    g_display->drawBitmap(scrX,scrY, icon_zuluscsi_mini,64,31 , WHITE);
                    break;
                }
                case SCREENSAVER_BOUNCING_DVDSTYLE_LOGO:
                {
                    drawBouncingLogo(width, height);
                    break;
                }
                case SCREENSAVER_BOUNCING_IMAGE:
                {
                    if (s_saverDevice >= 0)
                    {
                        drawBouncingImage(width, height);
                    }
                    else
                    {
                        drawBouncingLogo(width, height);
                    }
                    break;
                }
#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS
                case SCREENSAVER_HORIZONTAL_SCROLLING_ICONS:
                case SCREENSAVER_VERTICAL_RAINING_ICONS:
                {
                    int i;
                    int index = -1;
                    // look for inactive
                    for (i=0;i<MAX_OBJECT_FEW;i++)
                    {
                        if (!sA[i])
                        {
                            index = i;
                            break;
                        }
                    }

                    // Found an inactive
                    if (index > -1)
                    {
                        if (random(10) == 0)
                        {
                            sA[index] = true;

                            if (currentSelection == SCREENSAVER_HORIZONTAL_SCROLLING_ICONS)
                            {
                                points[index].set(-12, random(height - 10));
                                vectors[index].set(random(3)+1, 0);
                            }
                            else
                            {
                                points[index].set(random(width - 12), -12);
                                vectors[index].set(0, random(3)+1);
                            }
                            sT[index] = random(11);
                        }
                    }

                    for (i=0;i<MAX_OBJECT_FEW;i++)
                    {
                     if (sA[i])
                     {
                        points[i] += vectors[i];

                        if (currentSelection == SCREENSAVER_HORIZONTAL_SCROLLING_ICONS)
                        {
                            if (points[i].x > width - 1)
                            {
                                sA[i] = false;
                            }
                        }
                        else
                        {
                            if (points[i].y > height - 1)
                            {
                                sA[i] = false;
                            }
                        }
                     }
                    }

                    for (i=0;i<MAX_OBJECT_FEW;i++)
                    {
                     if (sA[i])
                     {
                        g_display->drawBitmap(points[i].x, points[i].y, GetIconByIndex(sT[i]),12,12 , WHITE);
                     }
                    }
                    break;
                }
#ifdef ENABLE_LIGHTSPEED_SCREEN_SAVERS
                case SCREENSAVER_LIGHTSPEED:
                {
                    int i;
                    int index = -1;
                    // look for inactive
                    for (i=0;i<MAX_OBJECT_MANY;i++)
                    {
                        if (!sA[i])
                        {
                            index = i;
                            break;
                        }
                    }

                    // Found an inactive
                    if (index > -1)
                    {
                        sA[index] = true;
                        size[index] = random(4);
                        points[index].set(width / 2, height / 2);

                        float tX, tY;
                        if (random(2) == 0)
                        {
                            tX = (random(2)==0) ? width - 1 : 0;
                            tY = random(height + 12)-12;
                        }
                        else
                        {
                            tX = random(width + 12)-12;
                            tY = (random(2)==0) ? height - 1 : 0;
                        }

                        Vec2D vec = Vec2D(points[index].x, points[index].y, tX, tY);
                        vectors[index].set(vec.normalized());
                        vectors[index] *= 0.5;
                        sT[index] = random(11);
                    }

                    for (i=0;i<MAX_OBJECT_MANY;i++)
                    {
                     if (sA[i])
                     {
                        vectors[i] *= 1.1; // speed it up a little
                        
                        points[i] += vectors[i];

                        if (points[i].x > width - 1 || points[i].x < -12)
                        {
                            sA[i] = false;
                        }
                        if (points[i].y > height - 1 || points[i].y < -12)
                        {
                            sA[i] = false;
                        }
                     }
                    }

                    for (i=0;i<MAX_OBJECT_MANY;i++)
                    {
                     if (sA[i])
                     {
                        if (size[i] == 0)
                        {
                            g_display->fillCircle((int)points[i].x, (int)points[i].y, 1, WHITE);
                            
                        }
                        else
                        {
                            g_display->drawPixel((int)points[i].x, (int)points[i].y, WHITE);
                        }
                     }
                    }
                    break;
                }
#endif
#endif
                default:
                    break;
            }
            
            g_display->display();
        }

        int delay = 0;
        switch(currentSelection)
        {
            case SCREENSAVER_RANDOM_DVDSTYLE_LOGO:
                delay = 5000;
                break;
            
            case SCREENSAVER_BOUNCING_DVDSTYLE_LOGO:
                delay = 200;
                break;

            case SCREENSAVER_BOUNCING_IMAGE:
                delay = s_saverDevice >= 0 ? IMAGE_FRAME_MS : 200;
                break;

#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS
            case SCREENSAVER_HORIZONTAL_SCROLLING_ICONS:
            case SCREENSAVER_VERTICAL_RAINING_ICONS:
                delay = 40;
                break;

#ifdef ENABLE_LIGHTSPEED_SCREEN_SAVERS
            case SCREENSAVER_LIGHTSPEED:
                delay = 40;
                break;
#endif        
#endif
        }
        nextScreenSaverChange = millis() + delay;
    }
}

void enterScreenSaver()
{
#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS
    int i;
    for (i=0;i<MAX_OBJECT_MANY;i++)
    {
        sA[i] = false;
    }
#endif

    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
    currentSelection = cfg->controlBoardScreenSaverStyle;
    if (currentSelection == SCREENSAVER_RANDOM)
    {
        currentSelection = random(TOTAL_SCREEN_SAVER)+1;
    }

    // The image saver shows the device of the screen it started on
    s_saverDevice = screenSaverDevice();
    s_imagePixel = 0;
    s_imageFrame = 0;

    enableScreen(currentSelection != SCREENSAVER_BLANK);
    
    nextScreenSaverChange = 0;
}

void exitScreenSaver()
{
    enableScreen(true);
    if (g_activeScreen != NULL)
    {
        g_activeScreen->forceDraw();
    }
}

static bool screenSaverRequested = false;

void requestScreenSaverNow()
{
    screenSaverRequested = true;
}

void screenSaverLoop()
{
    scsi_system_settings_t *cfg = g_scsi_settings.getSystem();

    // Started from a menu: wait for a loop without input, the press that chose it counts as input
    if (screenSaverRequested && !g_userInputDetected)
    {
        screenSaverRequested = false;
        if (!g_screenSaverActive)
        {
            g_screenSaverActive = true;
            screenSaverTimerStarted = false;
            enterScreenSaver();
        }
        return;
    }

    // Exit on input even when the idle timer is disabled, as the saver may have been started from a menu
    if (g_screenSaverActive && g_userInputDetected && cfg->controlBoardScreenSaverTimeSec == 0)
    {
        g_screenSaverActive = false;
        exitScreenSaver();
        return;
    }

    if (g_systemMode == SYSTEM_NORMAL && cfg->controlBoardScreenSaverTimeSec > 0)
    {
        if (!g_screenSaverActive)
        {
            // Screen saver timer hasn't been started
            if (!screenSaverTimerStarted)
            {
                if (!g_userInputDetected)
                {
                    screenSaverTimerStarted = true;
                    screenSaverStartTime = millis();
                }
            }
            else // Screen saver timer has started
            {
                if (g_userInputDetected) // but there was user input
                {
                    // So cancel the timer
                    screenSaverTimerStarted = false;
                }
                else
                {
                    // no user input, so check timers
                    long elaFromScreenSaverStartTime = millis() - screenSaverStartTime;
                    if (elaFromScreenSaverStartTime > (cfg->controlBoardScreenSaverTimeSec * 1000)) 
                    {
                        // Screen saver activated
                        g_screenSaverActive = true;
                        screenSaverTimerStarted = false;

                        enterScreenSaver();
                    }
                }
            }
        }
        else // screen saver is active
        {
            if (g_userInputDetected)
            {
                // Screen saver deactivated
                g_screenSaverActive = false;
                exitScreenSaver();
            }
        }
    }
}

#endif