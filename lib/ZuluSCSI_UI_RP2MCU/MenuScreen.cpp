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

#include "MenuScreen.h"

extern Screen *g_activeScreen;

// Box geometry, same as ZuluControl-firmware's popup menu on a 128x64 display
#define MENU_BOX_X 4
#define MENU_TITLE_Y 2
#define MENU_DIVIDER_Y 11
#define MENU_FIRST_ROW_Y 14
#define MENU_ROW_HEIGHT 8
#define MENU_TEXT_INSET_X 12

// 128x32: the box fills the display height, two items under the title
#define MENU_COMPACT_FIRST_ROW_Y 13
#define MENU_COMPACT_ROW_HEIGHT 9

// A menu with more items than fit shows its list three ways:
//  - the title view: the title, the line along the top of the box and the first items, with no
//    line along the bottom
//  - further down: no lines along the top or bottom, and the items a row of text apart from the
//    top of the box, four of them on 128x32
//  - the end view, once the last item would show: the line along the bottom is back, and the last
//    items are spaced as in the title view, three of them on 128x32
#define MENU_SCROLLED_ROW_HEIGHT 8
#define MENU_END_FIRST_ROW_Y 6
#define MENU_COMPACT_END_FIRST_ROW_Y 4

void MenuScreen::configure(int menuId, const char *title, const char *const *items, int count,
                           SCREEN_TYPE returnScreen, int returnIndex, MenuActionFn onSelect, void *ctx,
                           int ejectSelectsIndex, int initialSelection)
{
    _menuId = menuId;
    _title = title ? title : "";
    _items = items;
    _count = count > MENU_MAX_ITEMS ? MENU_MAX_ITEMS : count;
    _returnScreen = returnScreen;
    _returnIndex = returnIndex;
    _onSelect = onSelect;
    _ctx = ctx;
    _ejectSelectsIndex = ejectSelectsIndex;
    _selected = (initialSelection >= 0 && initialSelection < _count) ? initialSelection : 0;
    _scrollTop = 0;
    _generation++;
}

void MenuScreen::init(int index)
{
    Screen::init(index);
    initScrollers(0);
    clampScroll();
}

// The spacing of the items in the title and end views
int MenuScreen::itemSpacing()
{
    return isCompact() ? MENU_COMPACT_ROW_HEIGHT : MENU_ROW_HEIGHT;
}

// The whole display height, unless the menu fits a 128x64 display without scrolling
int MenuScreen::boxHeight()
{
    int height = _display->height();
    if (!isCompact())
    {
        int fit = MENU_FIRST_ROW_Y + _count * MENU_ROW_HEIGHT + 2;
        if (fit < height)
        {
            height = fit;
        }
    }
    return height;
}

int MenuScreen::titleViewRows()
{
    int firstY = isCompact() ? MENU_COMPACT_FIRST_ROW_Y : MENU_FIRST_ROW_Y;
    return (boxHeight() - 1 - firstY) / itemSpacing();
}

int MenuScreen::scrolledRows()
{
    return boxHeight() / MENU_SCROLLED_ROW_HEIGHT;
}

int MenuScreen::endViewFirstY()
{
    return isCompact() ? MENU_COMPACT_END_FIRST_ROW_Y : MENU_END_FIRST_ROW_Y;
}

int MenuScreen::endViewRows()
{
    return (boxHeight() - 1 - endViewFirstY()) / itemSpacing();
}

bool MenuScreen::allItemsFit()
{
    return _count <= titleViewRows();
}

// Scrolled down to where the last item would show, which is the end view
bool MenuScreen::atEnd(int top)
{
    return top > 0 && top + scrolledRows() - 1 >= _count;
}

// The first and last lines shown with top the first line scrolled to: 0 is the title, n item n - 1
int MenuScreen::firstLine(int top)
{
    if (top == 0)
    {
        return 0;
    }
    if (atEnd(top))
    {
        int first = _count - endViewRows() + 1;
        return first < 1 ? 1 : first;
    }
    return top;
}

int MenuScreen::lastLine(int top)
{
    if (top == 0)
    {
        return titleViewRows();
    }
    if (atEnd(top))
    {
        return _count;
    }
    return top + scrolledRows() - 1;
}

void MenuScreen::clampScroll()
{
    // The first item brings the title back with it, otherwise keep the selected item in view
    if (_selected <= 0)
    {
        _scrollTop = 0;
        return;
    }
    int line = _selected + 1;
    if (line >= firstLine(_scrollTop) && line <= lastLine(_scrollTop))
    {
        return;
    }

    // Down to show it on the bottom row, or up to show it on the top row. The end view shows
    // fewer items than the view before it, so going up into that view stops short of the end.
    int rows = scrolledRows();
    if (line > lastLine(_scrollTop))
    {
        _scrollTop = line - rows + 1;
    }
    else
    {
        _scrollTop = line < _count - rows ? line : _count - rows;
    }
    if (_scrollTop < 1)
    {
        _scrollTop = 1;
    }
}

void MenuScreen::draw()
{
    bool titleView = _scrollTop == 0;
    bool endView = atEnd(_scrollTop);
    int boxW = _display->width() - 2 * MENU_BOX_X;
    int boxH = boxHeight();
    int y = (_display->height() - boxH) / 2;

    // The sides, the top in the title view, and the bottom when nothing is below it
    _display->drawFastVLine(MENU_BOX_X, y, boxH, WHITE);
    _display->drawFastVLine(MENU_BOX_X + boxW - 1, y, boxH, WHITE);
    if (titleView)
    {
        _display->drawFastHLine(MENU_BOX_X, y, boxW, WHITE);
    }
    if (endView || allItemsFit())
    {
        _display->drawFastHLine(MENU_BOX_X, y + boxH - 1, boxW, WHITE);
    }

    // The title and its divider are the first line, scrolled off the top with the items
    if (titleView)
    {
        int16_t bx, by;
        uint16_t titleW, titleH;
        _display->getTextBounds(_title, 0, 0, &bx, &by, &titleW, &titleH);
        _display->setCursor(MENU_BOX_X + (boxW - titleW) / 2, y + MENU_TITLE_Y);
        _display->print(_title);
        _display->drawFastHLine(MENU_BOX_X + 2, y + MENU_DIVIDER_Y, boxW - 4, WHITE);
    }

    int firstItem = titleView ? 0 : firstLine(_scrollTop) - 1;
    int rows;
    int pitch;
    int rowsTop;
    if (titleView)
    {
        rows = titleViewRows();
        pitch = itemSpacing();
        rowsTop = y + (isCompact() ? MENU_COMPACT_FIRST_ROW_Y : MENU_FIRST_ROW_Y);
    }
    else if (endView)
    {
        rows = endViewRows();
        pitch = itemSpacing();
        rowsTop = y + endViewFirstY();
    }
    else
    {
        rows = scrolledRows();
        pitch = MENU_SCROLLED_ROW_HEIGHT;
        rowsTop = y;
    }

    int shown = 0;
    for (int row = 0; row < rows && firstItem + row < _count; row++)
    {
        int item = firstItem + row;
        int rowTop = rowsTop + row * pitch;
        if (item == _selected)
        {
            _display->drawBitmap(MENU_BOX_X + 2, rowTop, icon_select, 8, 8, WHITE);
        }
        _display->setCursor(MENU_BOX_X + MENU_TEXT_INSET_X, rowTop);
        _display->print(_items[item]);
        shown++;
    }

    // Lines above on the right of the top line, items below on the right of the bottom line,
    // over the end of a long item
    int triX = MENU_BOX_X + boxW - 3 - TRIANGLE_WIDTH;
    if (!titleView && shown > 0)
    {
        _display->fillRect(triX - 2, rowsTop, TRIANGLE_WIDTH + 2, 8, BLACK);
        drawTriangle(triX, rowsTop + 1, false);
    }
    if (firstItem + shown < _count && shown > 0)
    {
        int lastTop = rowsTop + (shown - 1) * pitch;
        _display->fillRect(triX - 2, lastTop, TRIANGLE_WIDTH + 2, 8, BLACK);
        drawTriangle(triX, lastTop + 2, true);
    }
}

void MenuScreen::closeToReturn()
{
    changeScreen(_returnScreen, _returnIndex);
}

void MenuScreen::activate(int index)
{
    // A message shown by the action shouldn't sit on top of the menu box
    _display->clearDisplay();

    // If the action changed screens, or opened another menu, leave it there,
    // otherwise go back to where the menu came from
    Screen *self = g_activeScreen;
    uint32_t generation = _generation;
    if (_onSelect)
    {
        _onSelect(_ctx, _menuId, index);
    }
    if (g_activeScreen == self && _generation == generation)
    {
        closeToReturn();
    }
}

void MenuScreen::rotaryChange(int direction)
{
    if (_count <= 0)
    {
        return;
    }
    if (direction > 0)
    {
        _selected = (_selected + 1) % _count;
    }
    else if (direction < 0)
    {
        _selected = (_selected - 1 + _count) % _count;
    }
    clampScroll();
    forceDraw();
}

void MenuScreen::shortRotaryPress()
{
    activate(_selected);
}

void MenuScreen::shortEjectPress()
{
    if (_ejectSelectsIndex >= 0)
    {
        activate(_ejectSelectsIndex);
    }
    else
    {
        closeToReturn();
    }
}

void MenuScreen::shortUserPress()
{
    closeToReturn();
}

void showMenu(int menuId, const char *title, const char *const *items, int count,
              SCREEN_TYPE returnScreen, int returnIndex, MenuActionFn onSelect, void *ctx,
              int ejectSelectsIndex, int initialSelection)
{
    _menuScreen->configure(menuId, title, items, count, returnScreen, returnIndex, onSelect, ctx,
                           ejectSelectsIndex, initialSelection);
    changeScreen(SCREEN_MENU, returnIndex);
}

// Eject confirmation menu state, "Insert" is only offered while ejected so each row's action is stored
enum
{
    EJECT_MENU_EJECT,
    EJECT_MENU_INSERT,
    EJECT_MENU_CANCEL
};

static struct
{
    int deviceId;
    SCREEN_TYPE returnScreen;
    const char *items[3];
    int actions[3];
    int count;
} s_ejectMenu;

static void onEjectMenu(void *ctx, int menuId, int selected)
{
    if (selected < 0 || selected >= s_ejectMenu.count)
    {
        return;
    }
    switch (s_ejectMenu.actions[selected])
    {
        case EJECT_MENU_EJECT:
            ejectDevice(s_ejectMenu.deviceId, s_ejectMenu.returnScreen);
            break;

        case EJECT_MENU_INSERT:
            insertDevice(s_ejectMenu.deviceId, s_ejectMenu.returnScreen);
            break;

        default:
            break;
    }
}

void showEjectMenu(int deviceId, SCREEN_TYPE returnScreen)
{
    int n = 0;
    s_ejectMenu.deviceId = deviceId;
    s_ejectMenu.returnScreen = returnScreen;

    // Media that is already ejected can only be inserted
    bool ejected = deviceIsEjected(deviceId);
    if (ejected)
    {
        s_ejectMenu.items[n] = "Insert";
        s_ejectMenu.actions[n++] = EJECT_MENU_INSERT;
    }
    else
    {
        s_ejectMenu.items[n] = "Eject";
        s_ejectMenu.actions[n++] = EJECT_MENU_EJECT;
    }
    s_ejectMenu.items[n] = "Cancel";
    s_ejectMenu.actions[n++] = EJECT_MENU_CANCEL;
    s_ejectMenu.count = n;

    // Pressing eject again picks the first item
    showMenu(0, ejected ? "Insert?" : "Eject?", s_ejectMenu.items, n, returnScreen, deviceId, onEjectMenu, NULL, 0);
}

#endif
