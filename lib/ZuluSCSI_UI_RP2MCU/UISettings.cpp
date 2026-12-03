/**
 * ZuluSCSI™ - Copyright (c) 2026 Rabbit Hole Computing™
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

#if defined(CONTROL_BOARD)

#include "UISettings.h"
#include "ScreenSaver.h"
#include "ZuluSCSI_settings.h"

static const int s_scrollSteps[TOTAL_SCROLL_STEPS] = {1, 10, 50};
static int s_scrollStepIndex = 0;

int getScrollStep()
{
    return s_scrollSteps[s_scrollStepIndex];
}

void setScrollStep(int step)
{
    s_scrollStepIndex = 0;
    for (int i = 0; i < TOTAL_SCROLL_STEPS; i++)
    {
        if (s_scrollSteps[i] == step)
        {
            s_scrollStepIndex = i;
        }
    }
}

int scrollStepByIndex(int index)
{
    if (index < 0 || index >= TOTAL_SCROLL_STEPS)
    {
        return s_scrollSteps[0];
    }
    return s_scrollSteps[index];
}

int getTextScrollRate()
{
    return g_scsi_settings.getSystem()->controlBoardTextScrollRate;
}

void setTextScrollRate(int rate)
{
    if (rate < -MAX_TEXT_SCROLL_RATE)
    {
        rate = -MAX_TEXT_SCROLL_RATE;
    }
    else if (rate > MAX_TEXT_SCROLL_RATE)
    {
        rate = MAX_TEXT_SCROLL_RATE;
    }
    g_scsi_settings.getSystem()->controlBoardTextScrollRate = rate;
}

bool isSimpleDisplay()
{
    return g_scsi_settings.getSystem()->controlBoardInterface == CONTROL_BOARD_INTERFACE_SIMPLE_DISPLAY;
}

static const int s_screenSaverOrder[SCREENSAVER_STYLE_COUNT] =
{
    SCREENSAVER_RANDOM,
    SCREENSAVER_BLANK,
    SCREENSAVER_BOUNCING_IMAGE,
    SCREENSAVER_RANDOM_DVDSTYLE_LOGO,
    SCREENSAVER_BOUNCING_DVDSTYLE_LOGO,
#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS
    SCREENSAVER_HORIZONTAL_SCROLLING_ICONS,
    SCREENSAVER_VERTICAL_RAINING_ICONS,
#ifdef ENABLE_LIGHTSPEED_SCREEN_SAVERS
    SCREENSAVER_LIGHTSPEED,
#endif
#endif
};

int screenSaverStyleAt(int position)
{
    if (position < 0 || position >= SCREENSAVER_STYLE_COUNT)
    {
        return SCREENSAVER_RANDOM;
    }
    return s_screenSaverOrder[position];
}

const char *screenSaverName(int style)
{
    switch (style)
    {
        case SCREENSAVER_RANDOM: return "Random";
        case SCREENSAVER_BLANK: return "Blank";
        case SCREENSAVER_RANDOM_DVDSTYLE_LOGO: return "Logo";
        case SCREENSAVER_BOUNCING_DVDSTYLE_LOGO: return "Bounce";
#ifdef ENABLE_HIGHER_LOAD_SCREEN_SAVERS
        case SCREENSAVER_HORIZONTAL_SCROLLING_ICONS: return "Scroll";
        case SCREENSAVER_VERTICAL_RAINING_ICONS: return "Rain";
#ifdef ENABLE_LIGHTSPEED_SCREEN_SAVERS
        case SCREENSAVER_LIGHTSPEED: return "Warp";
#endif
#endif
        case SCREENSAVER_BOUNCING_IMAGE: return "Image";
        default: return "?";
    }
}

#endif
