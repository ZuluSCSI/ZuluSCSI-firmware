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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

#if defined(CONTROL_BOARD)

#include "ui.h"
#include "SettingsScreen.h"
#include "MessageBox.h"
#include "UISettings.h"
#include "ScreenSaver.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_settings.h"

extern bool g_sdAvailable;
extern bool g_rebooting;
extern Screen *g_activeScreen;
extern bool g_log_to_sd;

// Rows, the order follows the ZuluControl-firmware settings screen with About last
enum
{
  ROW_SCROLL,
  ROW_TEXT_SCROLL,
  ROW_SAVER,
  ROW_DEBUG_LOG,
  ROW_SD_LOG,
  ROW_REBOOT,
  ROW_MSC_SD,
  ROW_MSC_IMAGE,
  ROW_ABOUT,
  ROW_CLOSE,     // back to the SCSI map, the same as the user and eject buttons
  ROW_COUNT
};

// Menus opened from the rows, the menu id is the row.
// The title is the first line, a row step above the first row, and scrolls off the top with the
// rows, so there's a row more once it has gone. It comes back when the first row is selected.
#define SETTINGS_ROW0_Y 16
#define SETTINGS_ROW_STEP 12
#define SETTINGS_VISIBLE_ROWS 4

#define SETTINGS_COMPACT_ROW0_Y 13
#define SETTINGS_COMPACT_ROW_STEP 10
#define SETTINGS_COMPACT_VISIBLE_ROWS 2

#define SETTINGS_TEXT_X 12

static const char *const s_onOffItems[] = {"On", "Off"};
// Off, loop 1 to MAX_TEXT_SCROLL_RATE_CHOICE, then bounce 1 to MAX_TEXT_SCROLL_RATE_CHOICE
#define TEXT_SCROLL_CHOICES (1 + 2 * MAX_TEXT_SCROLL_RATE_CHOICE)
static const char *const s_textScrollItems[TEXT_SCROLL_CHOICES] =
    {"Off", "1", "2", "3", "4", "5", "Bounce 1", "Bounce 2", "Bounce 3", "Bounce 4", "Bounce 5"};
static const int s_textScrollValues[TEXT_SCROLL_CHOICES] = {0, 1, 2, 3, 4, 5, -1, -2, -3, -4, -5};
static const char *const s_rebootItems[] = {"Reboot", "Cancel"};

void SettingsScreen::init(int index)
{
  Screen::init(index);
  initScrollers(0);

  if (!_preserveSelection)
  {
    _selected = 0;
    _top = 0;

    // Opened afresh, rather than coming back from one of its menus or About: closing returns to
    // the Info screen of the device when it was opened from there, through the Info menu,
    // otherwise to the SCSI map with that device selected
    SCREEN_TYPE from = g_previousScreenType == SCREEN_MENU ? _menuScreen->returnScreen() : g_previousScreenType;
    _returnScreen = from == SCREEN_INFO && index >= 0 && index < S2S_MAX_TARGETS ? SCREEN_INFO : SCREEN_MAIN;
  }
  _preserveSelection = false;
  clampScroll();
}

int SettingsScreen::visibleRows()
{
  return isCompact() ? SETTINGS_COMPACT_VISIBLE_ROWS : SETTINGS_VISIBLE_ROWS;
}

// _top is the first line shown, 0 is the title and n is row n - 1. The lines from _top to
// _top + visibleRows() are shown.
void SettingsScreen::clampScroll()
{
  if (_selected <= 0)
  {
    _top = 0;
    return;
  }
  int line = _selected + 1;
  int rows = visibleRows();
  if (line < _top)
  {
    _top = line;
  }
  else if (line > _top + rows)
  {
    _top = line - rows;
  }
}

void SettingsScreen::draw()
{
  bool compact = isCompact();

  // The title is the first line, scrolled off the top with the rows
  if (_top == 0)
  {
    _display->setCursor(0,0);
    _display->print(F("Settings"));
    _display->drawLine(0,10,112,10, 1);
    _display->drawBitmap(115, 0, g_sdAvailable ? icon_sd : icon_nosd, 12,12, WHITE);
  }

  scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
  int rowStep = compact ? SETTINGS_COMPACT_ROW_STEP : SETTINGS_ROW_STEP;
  int rows = visibleRows();
  // Where the title's line is, a row comes up into it once the title has gone
  int rowY = (compact ? SETTINGS_COMPACT_ROW0_Y : SETTINGS_ROW0_Y) - rowStep;

  for (int line = 0; line <= rows; line++)
  {
    int item = _top + line - 1;
    if (item < 0)
    {
      continue;
    }
    if (item >= ROW_COUNT)
    {
      break;
    }
    int y = rowY + line * rowStep;
    if (item == _selected)
    {
      _display->drawBitmap(2, y, icon_select, 8,8, WHITE);
    }

    _display->setCursor(SETTINGS_TEXT_X, y);
    switch (item)
    {
      case ROW_SCROLL:
        _display->print(F("Scroll: "));
        _display->print(getScrollStep());
        break;

      case ROW_TEXT_SCROLL:
      {
        int rate = getTextScrollRate();
        if (rate == 0)
        {
          _display->print(F("Text scroll: Off"));
        }
        else
        {
          _display->print(rate > 0 ? F("Text scroll: ") : F("Text bounce: "));
          _display->print(rate > 0 ? rate : -rate);
        }
        break;
      }

      case ROW_SAVER:
        _display->print(F("Saver: "));
        _display->print(screenSaverName(cfg->controlBoardScreenSaverStyle));
        break;

      case ROW_DEBUG_LOG:
        _display->print(F("Debug log: "));
        _display->print(g_log_debug ? "On" : "Off");
        break;

      case ROW_SD_LOG:
        _display->print(F("SD log: "));
        _display->print(g_log_to_sd ? "On" : "Off");
        break;

      case ROW_REBOOT:
        _display->print(F("Reboot"));
        break;

      case ROW_MSC_SD:
        _display->print(F("Mass SD Mode"));
        break;

      case ROW_MSC_IMAGE:
        _display->print(F("Mass Image Mode"));
        break;

      case ROW_ABOUT:
        _display->print(F("About"));
        break;

      case ROW_CLOSE:
        _display->print(F("Close"));
        break;
    }
  }

  // Lines above on the right of the top line, rows below on the right of the bottom line
  int triangleX = _display->width() - TRIANGLE_WIDTH - 2;
  if (_top > 0)
  {
    drawTriangle(triangleX, rowY + 1, false);
  }
  if (_top + rows < ROW_COUNT)
  {
    drawTriangle(triangleX, rowY + rowStep * rows + 2, true);
  }
}

void SettingsScreen::openMenu(int menuId, const char *title, int initialSelection)
{
  _preserveSelection = true;
  showMenu(menuId, title, _menuItems, _menuCount, SCREEN_SETTINGS, getOriginalIndex(),
           &SettingsScreen::onMenuAction, this, -1, initialSelection);
}

void SettingsScreen::shortRotaryPress()
{
  scsi_system_settings_t *cfg = g_scsi_settings.getSystem();
  int current = 0;
  _menuCount = 0;

  switch (_selected)
  {
    case ROW_SCROLL:
      for (int i = 0; i < TOTAL_SCROLL_STEPS; i++)
      {
        static const char *const stepLabels[TOTAL_SCROLL_STEPS] = {"1", "10", "50"};
        _menuItems[_menuCount] = stepLabels[i];
        _menuValues[_menuCount] = scrollStepByIndex(i);
        if (_menuValues[_menuCount] == getScrollStep())
        {
          current = _menuCount;
        }
        _menuCount++;
      }
      openMenu(ROW_SCROLL, "Scroll", current);
      break;

    case ROW_TEXT_SCROLL:
      for (int i = 0; i < TEXT_SCROLL_CHOICES; i++)
      {
        _menuItems[_menuCount] = s_textScrollItems[i];
        _menuValues[_menuCount] = s_textScrollValues[i];
        if (_menuValues[_menuCount] == getTextScrollRate())
        {
          current = _menuCount;
        }
        _menuCount++;
      }
      openMenu(ROW_TEXT_SCROLL, "Text scroll", current);
      break;

    case ROW_SAVER:
      for (int position = 0; position < SCREENSAVER_STYLE_COUNT && _menuCount < MENU_MAX_ITEMS; position++)
      {
        int style = screenSaverStyleAt(position);
        _menuItems[_menuCount] = screenSaverName(style);
        _menuValues[_menuCount] = style;
        if (style == cfg->controlBoardScreenSaverStyle)
        {
          current = _menuCount;
        }
        _menuCount++;
      }
      openMenu(ROW_SAVER, "Saver", current);
      break;

    case ROW_DEBUG_LOG:
    case ROW_SD_LOG:
    {
      bool on = _selected == ROW_DEBUG_LOG ? g_log_debug : g_log_to_sd;
      _menuItems[0] = s_onOffItems[0];
      _menuItems[1] = s_onOffItems[1];
      _menuValues[0] = 1;
      _menuValues[1] = 0;
      _menuCount = 2;
      openMenu(_selected, _selected == ROW_DEBUG_LOG ? "Debug log" : "SD log", on ? 0 : 1);
      break;
    }

    case ROW_REBOOT:
    case ROW_MSC_SD:
    case ROW_MSC_IMAGE:
    {
      _menuItems[0] = s_rebootItems[0];
      _menuItems[1] = s_rebootItems[1];
      _menuValues[0] = 1;
      _menuValues[1] = 0;
      _menuCount = 2;
      const char *title = _selected == ROW_REBOOT ? "Reboot?" : (_selected == ROW_MSC_SD ? "Mass SD Mode?" : "Mass Image Mode?");
      openMenu(_selected, title, 0);
      break;
    }

    case ROW_ABOUT:
      _preserveSelection = true;
      changeScreen(SCREEN_ABOUT, getOriginalIndex());
      break;

    case ROW_CLOSE:
      back();
      break;
  }
}

void SettingsScreen::reboot(uint32_t magic, const char *line1, const char *line2)
{
  volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
  *scratch0 = magic;
  g_rebooting = true;

  _messageBox->setBlockingMode(true);
  _messageBox->setText("-- Info --", line1, line2);
  changeScreen(MESSAGE_BOX, -1);
  g_activeScreen->tick();
}

void SettingsScreen::onMenuAction(void *ctx, int menuId, int selected)
{
  SettingsScreen *self = (SettingsScreen *)ctx;
  if (selected < 0 || selected >= self->_menuCount)
  {
    return;
  }
  int value = self->_menuValues[selected];
  volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);

  switch (menuId)
  {
    case ROW_SCROLL:
      setScrollStep(value);
      break;

    case ROW_TEXT_SCROLL:
      setTextScrollRate(value);
      break;

    case ROW_SAVER:
      g_scsi_settings.getSystem()->controlBoardScreenSaverStyle = value;
      break;

    case ROW_DEBUG_LOG:
      *scratch0 = 0;
      g_log_debug = value;
      break;

    case ROW_SD_LOG:
      *scratch0 = 0;
      g_log_to_sd = value;
      break;

    case ROW_REBOOT:
      if (value)
      {
        reboot(0, "Rebooting...", "");
      }
      break;

    case ROW_MSC_SD:
      if (value)
      {
        reboot(REBOOT_INTO_MASS_STORAGE_MAGIC_NUM, "Rebooting into", "MSC SD...");
      }
      break;

    case ROW_MSC_IMAGE:
      if (value)
      {
        reboot(REBOOT_INTO_MASS_STORAGE_IMAGES_MAGIC_NUM, "Rebooting into", "MSC Image...");
      }
      break;
  }
}

void SettingsScreen::rotaryChange(int direction)
{
  if (direction > 0)
  {
    _selected = (_selected + 1) % ROW_COUNT;
  }
  else if (direction < 0)
  {
    _selected = (_selected - 1 + ROW_COUNT) % ROW_COUNT;
  }
  clampScroll();
  forceDraw();
}

void SettingsScreen::back()
{
  changeScreen(_returnScreen, getOriginalIndex());
}

void SettingsScreen::shortUserPress()
{
  back();
}

void SettingsScreen::shortEjectPress()
{
  back();
}

#endif
