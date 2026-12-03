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

#include "SimpleScreen.h"
#include "UISettings.h"
#include "UISDNavigator.h"
#include "cache.h"
#include "control_global.h"
#include "ZuluSCSI_settings.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include <ctype.h>
#include <string.h>
#include <stdlib.h>

#define SIMPLE_MAX_ROWS 8
#define SIMPLE_CHAR_WIDTH 6       // a character at text size 1, with the blank column after it
#define SIMPLE_CHAR_HEIGHT 8      // and the blank row below it
#define SIMPLE_LINE_LEN 32        // more than the characters in a row at text size 1
#define SIMPLE_LOOP_GAP 3         // blanks between the end of a looping name and its start
#define SIMPLE_STEP_MS 400        // between the moves of a name too long for the rows
#define SIMPLE_PAUSE_MS 1000      // at the start of the name, and at its end when it bounces
#define SIMPLE_REVERT_MS 15000    // an image picked but not loaded, before the loaded one is back
#define SIMPLE_LOADING_MS 300     // inverted at least this long, so a load can be seen
#define SIMPLE_FLASH_MS 200       // inverted this long when an eject button on the ZuluSCSI is pressed
#define SIMPLE_LARGE_SIZE 4       // automatic size: this size text when the name fits it
#define SIMPLE_SMALL_SIZE 2       // and otherwise this, wrapped onto as many rows as fit

// How a name is laid out on the rows
enum
{
  SIMPLE_FITS_WORDS,  // wrapped at spaces
  SIMPLE_FITS_CHARS,  // running on from row to row, cut short when it doesn't scroll
  SIMPLE_SCROLLS      // running on from row to row, and moving
};

extern bool g_sdAvailable;

// Outside the screen object, which the RP2040 audio build puts in the little memory it reserves
// for the screens. There is only one simple screen.
// What is shown, the SCSI ID and a colon in front in device mode
static char s_text[MAX_PATH_LEN + 4];
// Folder mode: the image being looked at, as getImage() finds it
static char s_imagePath[MAX_PATH_LEN];
static char s_imageCue[MAX_PATH_LEN];

// A name without its extension, and without what sorts it at its start:
//  - removable  the digits at its start, then anything not a letter or digit after them, so
//               "002  1992-hits.iso" -> "1992-hits"
//  - otherwise  anything not a letter or digit at its start, so "- 2fast.img" -> "2fast"
// A name that would be left with nothing is kept whole.
static void simpleName(const char *name, char *out, size_t size, bool removable)
{
  size_t len = strlen(name);

  // An extension is 1 to 5 letters and digits after the last dot, with a letter among them,
  // so "Vol. 1" and "Vol.2" keep theirs
  const char *dot = strrchr(name, '.');
  if (dot != NULL && dot != name)
  {
    const char *ext = dot + 1;
    size_t extLen = strlen(ext);
    bool isExtension = extLen >= 1 && extLen <= 5;
    bool letter = false;
    for (size_t i = 0; isExtension && i < extLen; i++)
    {
      unsigned char c = ext[i];
      isExtension = isalnum(c);
      letter = letter || isalpha(c);
    }
    if (isExtension && letter)
    {
      len = dot - name;
    }
  }

  size_t start = 0;
  if (removable)
  {
    while (start < len && isdigit((unsigned char)name[start]))
    {
      start++;
    }
    while (start < len && !isalnum((unsigned char)name[start]))
    {
      start++;
    }
  }
  else
  {
    while (start < len && !isalnum((unsigned char)name[start]))
    {
      start++;
    }
  }
  if (start >= len)
  {
    start = 0;
  }

  len -= start;
  if (len > size - 1)
  {
    len = size - 1;
  }
  memcpy(out, name + start, len);
  out[len] = '\0';
}

// "CD30_2048_004_1992_hits.iso" -> "004_1992_hits.iso": the start of an image name that ZuluSCSI
// reads the device type, SCSI ID, LUN and block size from, and the space, dash or underscore
// after it. The ID is read as scsiParseId() reads it, and the block size as getBlockSize() does,
// 8 to 65536, so the "_004" of "CD30_004_1992_hits.iso" isn't one. Returns name itself when it
// doesn't start that way.
static const char *withoutDevicePrefix(const char *name)
{
  static const char types[][3] = {"hd", "cd", "fd", "mo", "re", "tp", "zp", "ne", "am", "sn"};
  bool typed = false;
  for (size_t i = 0; i < sizeof(types) / sizeof(types[0]) && !typed; i++)
  {
    typed = tolower((unsigned char)name[0]) == types[i][0] && tolower((unsigned char)name[1]) == types[i][1];
  }
  if (!typed)
  {
    return name;
  }

  const char *p = name + 2;
  int8_t id = scsiParseId(*p);
  if ((id >= 0 && id < S2S_MAX_TARGETS) || tolower((unsigned char)*p) == DYNAMIC_SCSI_ID_CHAR)
  {
    p++;
    if (isdigit((unsigned char)*p))
    {
      p++; // LUN
    }
  }
  if (*p == '_' && isdigit((unsigned char)p[1]))
  {
    char *end;
    unsigned long blockSize = strtoul(p + 1, &end, 10);
    if (blockSize >= 8 && blockSize <= 64 * 1024)
    {
      p = end;
    }
  }
  while (*p == ' ' || *p == '-' || *p == '_')
  {
    p++;
  }
  return p;
}

// The longest run of characters without a space
static int longestWord(const char *text)
{
  int longest = 0;
  int run = 0;
  for (; *text; text++)
  {
    run = *text == ' ' ? 0 : run + 1;
    if (run > longest)
    {
      longest = run;
    }
  }
  return longest;
}

// Breaks text into lines of up to columns characters at spaces, or mid word when a word is
// longer than a line, filling in up to maxLines starts and lengths. Returns how many lines it
// needs, maxLines + 1 when that's more.
static int wrapWords(const char *text, int columns, int maxLines, int *starts, int *lengths)
{
  int len = strlen(text);
  int pos = 0;
  int lines = 0;
  while (lines <= maxLines)
  {
    while (pos < len && text[pos] == ' ')
    {
      pos++;
    }
    if (pos >= len)
    {
      break;
    }

    int take = len - pos;
    int next = len;
    if (take > columns)
    {
      // The last space that fits, the line can end right before it
      take = columns;
      next = pos + columns;
      for (int i = columns; i > 0; i--)
      {
        if (text[pos + i] == ' ')
        {
          take = i;
          next = pos + i + 1;
          break;
        }
      }
    }
    while (take > 1 && text[pos + take - 1] == ' ')
    {
      take--;
    }

    if (lines < maxLines)
    {
      starts[lines] = pos;
      lengths[lines] = take;
    }
    lines++;
    pos = next;
  }
  return lines;
}

bool SimpleScreen::hasImageFolder(int scsiId)
{
  return g_devices[scsiId].Active && g_devices[scsiId].BrowseMethod == BROWSE_METHOD_IMDDIR;
}

// The next device after from in direction, round the SCSI IDs, that is active or has an image
// folder. It can be from itself, and from -1 with direction 1 starts at ID 0. -1 when there's none.
int SimpleScreen::nextDevice(int from, int direction, bool withImageFolder)
{
  for (int i = 1; i <= S2S_MAX_TARGETS; i++)
  {
    int id = ((from + direction * i) % S2S_MAX_TARGETS + S2S_MAX_TARGETS) % S2S_MAX_TARGETS;
    if (withImageFolder ? hasImageFolder(id) : g_devices[id].Active)
    {
      return id;
    }
  }
  return -1;
}

void SimpleScreen::init(int index)
{
  Screen::init(index);
  // The name is moved along by tick(), not by a scroller
  initScrollers(0);

  // Coming back after an image was loaded some other way, or the SD card changed
  applyPendingImageLoad();
  if (_loading || _flashing)
  {
    _loading = false;
    _flashing = false;
    _display->invertDisplay(false);
  }

  // A device with an image folder, the one asked for when it has one
  bool valid = index >= 0 && index < S2S_MAX_TARGETS;
  int folderDevice = valid && hasImageFolder(index) ? index : nextDevice(-1, 1, true);
  _folderMode = folderDevice >= 0;
  if (_folderMode)
  {
    _scsiId = folderDevice;
    syncDeviceImage(_scsiId);
    showLoadedImage();
  }
  else
  {
    _scsiId = valid && g_devices[index].Active ? index : nextDevice(-1, 1, false);
    if (_scsiId >= 0)
    {
      syncDeviceImage(_scsiId);
    }
    showDevice();
  }
}

void SimpleScreen::sdCardStateChange(bool cardIsPresent)
{
  // The device list is rebuilt, init() starts again from it
  _scsiId = -1;
  _picked = false;
  if (_loading || _flashing)
  {
    _loading = false;
    _flashing = false;
    _display->invertDisplay(false);
  }
}

void SimpleScreen::ejectPressed()
{
  flash();
  if (!_folderMode)
  {
    // Shown from tick(), this is called from the middle of handling the eject
    _ejectNext = true;
  }
}

void SimpleScreen::flash()
{
  _flashing = true;
  _flashUntil = make_timeout_time_ms(SIMPLE_FLASH_MS);
  _display->invertDisplay(!_loading);
}

// Folder mode: the image at index in the flat list of the device's folder, its name in
// g_tmpFilename and its folder in s_imagePath. False when there's no such image.
bool SimpleScreen::getImage(int index, NAV_OBJECT_TYPE &type)
{
  DeviceMap &map = g_devices[_scsiId];
  u_int64_t size;
  g_tmpFilename[0] = '\0';
  s_imagePath[0] = '\0';
  if (index < 0 || index >= _total)
  {
    return false;
  }
  if (g_cacheActive)
  {
    getCacheFile(_scsiId, '_', index, g_tmpFilename, s_imagePath, size, type, s_imageCue);
  }
  else if (!SDNavFileByIndexRecursive.GetObjectByIndexRecursive(map.RootFolder, index, g_tmpFilename, s_imagePath,
                                                                MAX_PATH_LEN, size, type, s_imageCue))
  {
    return false;
  }
  return g_tmpFilename[0] != '\0';
}

// Folder mode: show the loaded image, and find it in the folder for the rotary to go on from
void SimpleScreen::showLoadedImage()
{
  DeviceMap &map = g_devices[_scsiId];
  _total = map.TotalFlatFiles;
  _index = -1;
  if (map.LoadedObject[0] != '\0')
  {
    if (g_cacheActive)
    {
      _index = findCacheFile(_scsiId, '_', map.LoadedObject, map.Path);
    }
    else
    {
      _index = SDNavFindItemIndexByNameAndPathRecursive.FindItemIndexByNameAndPathRecursive(map.RootFolder, map.LoadedObject, map.Path);
    }
  }
  _loadedIndex = _index;
  _picked = false;
  setText(-1, map.LoadedObject, true);
}

// Device mode: the SCSI ID and its image
void SimpleScreen::showDevice()
{
  if (_scsiId < 0)
  {
    strcpy(s_text, g_sdAvailable ? "No devices" : "No SD card");
    resetScroll();
    return;
  }
  setText(_scsiId, g_devices[_scsiId].LoadedObject, g_devices[_scsiId].IsRemovable);
}

// The name of an image to show. With scsiId, in device mode, also without the type, ID, LUN and
// block size at its start, and for a device that isn't removable after the SCSI ID and a colon,
// since its eject button steps through the SCSI IDs.
void SimpleScreen::setText(int scsiId, const char *name, bool removable)
{
  int n = 0;
  if (name[0] == '\0')
  {
    name = "No image";
  }
  if (scsiId >= 0)
  {
    if (!removable)
    {
      n = snprintf(s_text, sizeof(s_text), "%d:", scsiId);
    }
    // "HD4_512 my_image.bin" shows as "4:my_image" and "CD30_2048_004_1992_hits.iso" as
    // "1992_hits", unless that leaves nothing
    simpleName(withoutDevicePrefix(name), s_text + n, sizeof(s_text) - n, removable);
    if (s_text[n] != '\0')
    {
      resetScroll();
      return;
    }
  }
  simpleName(name, s_text + n, sizeof(s_text) - n, removable);
  resetScroll();
}

// How many characters fit in a row of text of a size, the last character's blank column can
// fall off the edge
static int columnsFor(int width, int size)
{
  int columns = (width + size) / (SIMPLE_CHAR_WIDTH * size);
  return columns > SIMPLE_LINE_LEN - 1 ? SIMPLE_LINE_LEN - 1 : columns;
}

// How many rows, at what text size, and how many characters fit in a row, from the name shown
// and the display height: large text when the name fits it without breaking a word, on 128x32
// one row of 5 characters and on 128x64 two. Otherwise smaller text, wrapped onto as many rows
// as fit, 2 on 128x32 and 4 on 128x64.
void SimpleScreen::layout(int &rows, int &size, int &columns)
{
  int height = _display->height();
  int width = _display->width();

  size = SIMPLE_LARGE_SIZE;
  if (size * SIMPLE_CHAR_HEIGHT <= height)
  {
    rows = height / (size * SIMPLE_CHAR_HEIGHT);
    columns = columnsFor(width, size);
    int starts[SIMPLE_MAX_ROWS];
    int lengths[SIMPLE_MAX_ROWS];
    if (longestWord(s_text) <= columns && wrapWords(s_text, columns, rows, starts, lengths) <= rows)
    {
      return;
    }
  }
  size = SIMPLE_SMALL_SIZE;
  rows = height / (size * SIMPLE_CHAR_HEIGHT);
  if (rows < 1)
  {
    rows = 1;
  }
  else if (rows > SIMPLE_MAX_ROWS)
  {
    rows = SIMPLE_MAX_ROWS;
  }
  columns = columnsFor(width, size);
}

int SimpleScreen::fit(int rows, int columns)
{
  int starts[SIMPLE_MAX_ROWS];
  int lengths[SIMPLE_MAX_ROWS];
  if (wrapWords(s_text, columns, rows, starts, lengths) <= rows)
  {
    return SIMPLE_FITS_WORDS;
  }
  if ((int)strlen(s_text) <= rows * columns || getTextScrollRate() == 0)
  {
    return SIMPLE_FITS_CHARS;
  }
  return SIMPLE_SCROLLS;
}

// The top of a row of text, in the middle of its share of the display height
int SimpleScreen::rowY(int row, int rows, int size)
{
  int height = _display->height();
  return row * height / rows + (height / rows - SIMPLE_CHAR_HEIGHT * size) / 2;
}

void SimpleScreen::resetScroll()
{
  _offset = 0;
  _backwards = false;
  _nextStep = make_timeout_time_ms(SIMPLE_PAUSE_MS);
}

// Moves a name too long for the rows along when it's time, returns true when it moved
bool SimpleScreen::scrollTick()
{
  int rate = getTextScrollRate();
  if (rate == 0 || absolute_time_diff_us(get_absolute_time(), _nextStep) > 0)
  {
    return false;
  }
  int rows, size, columns;
  layout(rows, size, columns);
  if (fit(rows, columns) != SIMPLE_SCROLLS)
  {
    return false;
  }

  int len = strlen(s_text);
  if (rate > 0)
  {
    // Loops round, and always stops at the start of the name for a while as it comes round
    _offset += rate;
    if (_offset >= len + SIMPLE_LOOP_GAP)
    {
      _offset = 0;
    }
    _nextStep = make_timeout_time_ms(_offset == 0 ? SIMPLE_PAUSE_MS : SIMPLE_STEP_MS);
    return true;
  }

  // Bounces between the start of the name and its end at the end of the last row, stopping a
  // while at each
  int max = len - rows * columns;
  bool turned = false;
  if (_backwards)
  {
    _offset += rate;
    if (_offset <= 0)
    {
      _offset = 0;
      turned = true;
    }
  }
  else
  {
    _offset -= rate;
    if (_offset >= max)
    {
      _offset = max;
      turned = true;
    }
  }
  if (turned)
  {
    _backwards = !_backwards;
  }
  _nextStep = make_timeout_time_ms(turned ? SIMPLE_PAUSE_MS : SIMPLE_STEP_MS);
  return true;
}

void SimpleScreen::tick()
{
  if (_flashing && absolute_time_diff_us(get_absolute_time(), _flashUntil) <= 0)
  {
    _flashing = false;
    _display->invertDisplay(_loading);
  }

  if (_loading)
  {
    // Inverted until the image has loaded, and for long enough to see
    if (g_pendingLoadComplete > -1 && absolute_time_diff_us(get_absolute_time(), _loadingUntil) <= 0)
    {
      applyPendingImageLoad();
      _loading = false;
      _display->invertDisplay(_flashing);
    }
  }
  else if (_ejectNext)
  {
    // The next SCSI ID that is used, round from the last to the first
    _ejectNext = false;
    int id = nextDevice(_scsiId, 1, false);
    if (id >= 0)
    {
      _scsiId = id;
      syncDeviceImage(_scsiId);
      showDevice();
      forceDraw();
    }
  }
  else if (_picked)
  {
    if (absolute_time_diff_us(get_absolute_time(), _revertAt) <= 0)
    {
      showLoadedImage();
      forceDraw();
    }
  }
  else if (_scsiId >= 0 && syncDeviceImage(_scsiId))
  {
    // The image was changed some other way, e.g. by the eject button or the web UI
    if (_folderMode)
    {
      showLoadedImage();
    }
    else
    {
      showDevice();
    }
    forceDraw();
  }

  if (scrollTick())
  {
    forceDraw();
  }
  Screen::tick();
}

void SimpleScreen::draw()
{
  int rows, size, columns;
  layout(rows, size, columns);
  int width = _display->width();
  int len = strlen(s_text);
  char line[SIMPLE_LINE_LEN];

  _display->setTextSize(size);
  int layoutType = fit(rows, columns);
  if (layoutType == SIMPLE_FITS_WORDS)
  {
    // Each line in the middle, and the lines in the middle of the rows
    int starts[SIMPLE_MAX_ROWS];
    int lengths[SIMPLE_MAX_ROWS];
    int lines = wrapWords(s_text, columns, rows, starts, lengths);
    int firstRow = (rows - lines) / 2;
    for (int i = 0; i < lines; i++)
    {
      memcpy(line, &s_text[starts[i]], lengths[i]);
      line[lengths[i]] = '\0';
      int lineWidth = lengths[i] * SIMPLE_CHAR_WIDTH * size - size;
      _display->setCursor((width - lineWidth) / 2, rowY(firstRow + i, rows, size));
      _display->print(line);
    }
  }
  else
  {
    // Runs on from row to row, the rows in the middle of the display. Scrolling it starts at
    // _offset, and when it loops its start follows its end after a gap.
    bool scrolls = layoutType == SIMPLE_SCROLLS;
    bool loops = scrolls && getTextScrollRate() > 0;
    int offset = scrolls ? _offset : 0;
    int used = scrolls ? rows : (len + columns - 1) / columns;
    if (used > rows)
    {
      used = rows;
    }
    int firstRow = (rows - used) / 2;
    int x = (width - (columns * SIMPLE_CHAR_WIDTH * size - size)) / 2;
    for (int row = 0; row < used; row++)
    {
      int n = 0;
      for (int c = 0; c < columns; c++)
      {
        int pos = offset + row * columns + c;
        if (loops)
        {
          pos %= len + SIMPLE_LOOP_GAP;
        }
        else if (pos >= len)
        {
          break;
        }
        line[n++] = pos < len ? s_text[pos] : ' ';
      }
      line[n] = '\0';
      _display->setCursor(x < 0 ? 0 : x, rowY(firstRow + row, rows, size));
      _display->print(line);
    }
  }
  _display->setTextSize(1);
}

void SimpleScreen::rotaryChange(int direction)
{
  if (direction == 0 || _loading)
  {
    return;
  }

  if (_folderMode)
  {
    if (_total <= 0)
    {
      return;
    }
    if (_index < 0)
    {
      _index = direction > 0 ? 0 : _total - 1;
    }
    else
    {
      _index = (_index + (direction > 0 ? 1 : _total - 1)) % _total;
    }
    NAV_OBJECT_TYPE type;
    getImage(_index, type);
    setText(-1, g_tmpFilename, true);

    // Back on the loaded image there's nothing to load
    _picked = _index != _loadedIndex;
    _revertAt = make_timeout_time_ms(SIMPLE_REVERT_MS);
  }
  else
  {
    int id = nextDevice(_scsiId, direction > 0 ? 1 : -1, false);
    if (id < 0)
    {
      return;
    }
    _scsiId = id;
    syncDeviceImage(_scsiId);
    showDevice();
  }
  forceDraw();
}

void SimpleScreen::shortRotaryPress()
{
  if (!_folderMode || !_picked || _loading)
  {
    return;
  }

  NAV_OBJECT_TYPE type;
  if (!getImage(_index, type))
  {
    return;
  }
  if (strlen(s_imagePath) + 1 + strlen(g_tmpFilename) > MAX_PATH_LEN - 1)
  {
    logmsg("Control board: the path of ", g_tmpFilename, " is too long to load it");
    return;
  }
  strcpy(g_tmpFilepath, s_imagePath);
  strcat(g_tmpFilepath, "/");
  strcat(g_tmpFilepath, g_tmpFilename);

  setPendingImageLoad(_scsiId, g_tmpFilepath);
  UpdateDeviceInfo(_scsiId, g_tmpFilepath, s_imagePath, g_tmpFilename, type);
  _loadedIndex = _index;
  _picked = false;

  _loading = true;
  _loadingUntil = make_timeout_time_ms(SIMPLE_LOADING_MS);
  _display->invertDisplay(true);
}

void SimpleScreen::shortUserPress()
{
  if (!_folderMode || _loading)
  {
    return;
  }
  int id = nextDevice(_scsiId, 1, true);
  if (id < 0 || id == _scsiId)
  {
    return;
  }
  _scsiId = id;
  syncDeviceImage(_scsiId);
  showLoadedImage();
  forceDraw();
}

#endif
