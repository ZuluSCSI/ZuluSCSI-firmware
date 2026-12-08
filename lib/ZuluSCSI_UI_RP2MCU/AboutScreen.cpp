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

#include "AboutScreen.h"
#include "control_global.h"

void AboutScreen::init(int index)
{
  Screen::init(index);
  initScrollers(0);
}

void AboutScreen::draw()
{
  if (isCompact())
  {
    _display->drawBitmap(0, 1, icon_zuluscsi_mini, 64, 31, WHITE);
    printWrappedCentered(g_log_short_firmwareversion, 63, _display->width() - 63);
  }
  else
  {
    _display->drawBitmap(6, 0, icon_zuluscsi, 115, 56, WHITE);
    printCenteredText(g_log_short_firmwareversion, 56);
  }
}

void AboutScreen::dismiss()
{
  // The index is the device the Settings screen returns to
  changeScreen(SCREEN_SETTINGS, getOriginalIndex());
}

void AboutScreen::shortRotaryPress() { dismiss(); }
void AboutScreen::shortUserPress() { dismiss(); }
void AboutScreen::shortEjectPress() { dismiss(); }
void AboutScreen::rotaryChange(int direction) { dismiss(); }

#endif
