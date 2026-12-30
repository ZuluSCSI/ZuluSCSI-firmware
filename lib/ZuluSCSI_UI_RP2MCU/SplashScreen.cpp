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

#include "SplashScreen.h"
#include "SystemMode.h"
#include "ZuluSCSI_log.h"

#include "control_global.h"

extern SYSTEM_MODE g_systemMode;

void SplashScreen::shortUserPress()
{
  if (g_systemMode == SYSTEM_INITIATOR)
  {
    return; // the settings are for the emulated devices
  }
  changeScreen(SCREEN_SETTINGS, -1);
}

void SplashScreen::draw()
{
  _display->setTextSize(1);
  _display->setTextColor(SSD1306_WHITE);
  if (isCompact())
  {
    // Small logo on the left, banner wrapped onto as many lines as it needs on the right
    // The logo's right most pixel is at x = 62
    _display->drawBitmap(0, 1, icon_zuluscsi_mini, 64, 31, WHITE);
    printWrappedCentered(_bannerText, 63, _display->width() - 63);
    return;
  }
  _display->drawBitmap(6,0, icon_zuluscsi, 115,56, WHITE);
  printCenteredText(_bannerText, 56);
}

void SplashScreen::setBannerText(const char *text)
{
  strcpy(_bannerText, text);
}
void SplashScreen::init(int index)
{
  Screen::init(index);

  _display->clearDisplay();

  draw();
  
  _display->display();

#ifdef SCREEN_SHOTS
    saveScreenShot();
#endif 
}

void SplashScreen::rotaryChange(int direction)
{
  
}

#endif