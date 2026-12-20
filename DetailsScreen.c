/*
htop - DetailsScreen.c
(C) 2026 htop dev team
Released under the GNU GPLv2+, see the COPYING file
in the source distribution for its full text.
*/

#include "CRT.h"
#include "InfoScreen.h"
#include "Vector.h"
#include "config.h" // IWYU pragma: keep

#include "DetailsScreen.h"

#include <limits.h>
#include <stdint.h>

#include "DynamicColumn.h"
#include "ListItem.h"
#include "Object.h"
#include "Platform.h"
#include "Process.h"
#include "ProcessTable.h"
#include "RichString.h"
#include "Settings.h"
#include "XUtils.h"

static void DetailsScreenItem_init(DetailsScreenItem* this, DetailsScreen* screen) {
   ListItem_init((ListItem*) this, "", 0);
   this->screen = screen;
}

static void DetailsScreenItem_display(const Object* cast, RichString* out) {
   const DetailsScreenItem* this = (const DetailsScreenItem*) cast;
   const Process* process = this->screen->super.process;

   const Row* row = (const Row*) process;
   if (this->isDynamicColumn) {
      As_Row(row)->writeField(row, out, this->dynamicColumnKey);
   } else {
      switch (this->staticColumnKey) {
         case COMM: {
            RichString_writeAscii(out, CRT_colors[DEFAULT_COLOR], this->screen->commandString);
            break;
         }
         case USER:
            if (process->user) {
               RichString_writeAscii(out, CRT_colors[DEFAULT_COLOR], process->user);
            } else {
               char* uidString;
               xAsprintf(&uidString, "%d", process->st_uid);
               RichString_writeAscii(out, CRT_colors[DEFAULT_COLOR], uidString);
               free(uidString);
            }
            break;
         default:
            As_Row(row)->writeField(row, out, this->staticColumnKey);
      }
   }
}

const ObjectClass DetailsScreenItem_class = {
   .extends = Class(ListItem),
   .display = DetailsScreenItem_display,
};

static void checkDynamicNameWidth(ht_key_t ATTR_UNUSED key, void* value, void* maxToUpdate) {
   size_t* result = maxToUpdate;
   DynamicColumn* column = value;

   const char* willDisplay = column->heading ? column->heading : column->name;
   size_t current = 0;
   if (willDisplay != NULL)
      current = strlen(willDisplay);

   if (current > *result)
      *result = current;
}

static int computeStatisticNameWidth(const Machine* host) {
   size_t max = 0;
   for (int i = 1; i < LAST_PROCESSFIELD; i++) {
      if (!Process_fields[i].name)
         continue;

      size_t current = strlen(Process_fields[i].name);
      if (current > max)
         max = current;
   }

   Hashtable_foreach(host->settings->dynamicColumns, checkDynamicNameWidth, &max);

   return (int) max;
}

static void addDynamicColumnPanelItems(ht_key_t key, void* ATTR_UNUSED value, void* castDetailsScreen) {
   DetailsScreen* screen = castDetailsScreen;
   Panel* panel = screen->super.display;

   DetailsScreenItem* this = AllocThis(DetailsScreenItem);
   DetailsScreenItem_init(this, screen);
   this->dynamicColumnKey = key;
   this->isDynamicColumn = true;

   Panel_add(panel, (Object *) this);
}

static const char* const DetailsScreenFunctions[] = {"Search ", "Filter ", "Refresh", "Done   ", NULL};

static const char* const DetailsScreenKeys[] = {"F3", "F4", "F5", "Esc"};

static const int DetailsScreenEvents[] = {KEY_F(3), KEY_F(4), KEY_F(5), 27};

DetailsScreen* DetailsScreen_new(const Process* process, Machine* host, bool pauseUpdates) {
   DetailsScreen* this = AllocThis(DetailsScreen);
   this->host = host;
   this->statsWidth = computeStatisticNameWidth(host);
   this->pid = Process_getPid(process);

   this->commandString = xStrdup(Process_getCommand(process));
   String_stripControlChars(this->commandString);

   this->doUpdates = !pauseUpdates;

   Platform_gettime_realtime(&host->realtime, &host->realtimeMs);
   this->lastUpdate = ((double)host->realtime.tv_sec * 10) + ((double)host->realtime.tv_nsec / 100000000L);

   char* headerBuffer;
   xAsprintf(&headerBuffer, "%*s VALUE", this->statsWidth, "STATISTIC");
   InfoScreen_init(&this->super, process, NULL, LINES - 2, headerBuffer);

   // Need to re-create the panel so we can use the overridden .display function
   Panel_delete((Object *) this->super.display);
   FunctionBar* bar = FunctionBar_new(DetailsScreenFunctions, DetailsScreenKeys, DetailsScreenEvents);
   this->super.display = Panel_new(0, 1, COLS, LINES - 2, Class(DetailsScreenItem), false, bar);

   IncSet_delete(this->super.inc);
   this->super.inc = IncSet_new(bar);

   Vector_delete(this->super.lines);
   this->super.lines = Vector_new(Vector_type(this->super.display->items), true, VECTOR_DEFAULT_SIZE);

   Panel_setHeader(this->super.display, headerBuffer);
   free(headerBuffer);

   for (int i = 1; i < LAST_PROCESSFIELD; i++) {
      if (!Process_fields[i].name)
         continue;

      // FIX: Currently fails an assertion in Panel_add, I suspect because these are not ListItems anymore
      DetailsScreenItem* field = AllocThis(DetailsScreenItem);
      DetailsScreenItem_init(field, this);
      field->isDynamicColumn = false;
      field->staticColumnKey = i;
      Panel_add(this->super.display, (Object*) field);
   }

   Hashtable_foreach(this->host->settings->dynamicColumns, addDynamicColumnPanelItems, this);

   return this;
}

void DetailsScreen_delete(Object* this) {
   free(((DetailsScreen*) this)->commandString);
   this = (Object*) InfoScreen_done((InfoScreen*) this);
   free(this);
}

static void DetailsScreen_draw(InfoScreen* super) {
   DetailsScreen* this = (DetailsScreen*) super;
   InfoScreen_drawTitled(super, "Details of process %d - %s", this->pid, this->commandString);
}

static void DetailsScreen_scan(InfoScreen* super) {
   Panel* panel = super->display;
   DetailsScreen* this = (DetailsScreen*) super;
   int idx = Panel_getSelectedIndex(panel);
   const int currentScrollV = panel->scrollV;
   Panel_prune(panel);
   Vector_prune(super->lines);

   if (this->doUpdates) {
      uint32_t oldFlags = this->host->settings->ss->flags;
      this->host->settings->ss->flags = UINT32_MAX;
      Machine_scan(this->host);
      Machine_scanTables(this->host);
      this->host->settings->ss->flags = oldFlags;
   }

   // Must reacquire instead of getting from super since Machine_scan could detect a killed process
   // If the process is killed, super->process points to freed memory!
   super->process = ProcessTable_findProcess((ProcessTable*) this->host->processTable, this->pid);
   if (super->process == NULL) {
      InfoScreen_addLine(super, "This process terminated or was killed.");
      this->doUpdates = false;
      return;
   }

   free(this->commandString);
   this->commandString = xStrdup(Process_getCommand(super->process));
   String_stripControlChars(this->commandString);

   Vector_insertionSort(super->lines);
   Vector_insertionSort(panel->items);
   Panel_setSelected(panel, idx);
   panel->scrollV = currentScrollV;
}

static void DetailsScreen_update(InfoScreen* super) {
   DetailsScreen* this = (DetailsScreen*) super;
   if (!this->doUpdates)
      return;

   Machine* host = this->host;
   Platform_gettime_realtime(&host->realtime, &host->realtimeMs);
   double newTime = ((double)host->realtime.tv_sec * 10) + ((double)host->realtime.tv_nsec / 100000000L);
   double timeSinceUpdate = newTime - this->lastUpdate;

   // Negative time since -> newTime < lastUpdate -> something strange happened to the clock
   // Trigger a refresh in this case so we can get regular updates back on track
   if (timeSinceUpdate < 0 || timeSinceUpdate > host->settings->delay) {
      this->lastUpdate = newTime;
      InfoScreen_scan(super);
      InfoScreen_draw(super);
   }
}

const InfoScreenClass DetailsScreen_class = {
   .super = {
      .extends = Class(Object),
      .delete = DetailsScreen_delete
   },
   .scan = DetailsScreen_scan,
   .draw = DetailsScreen_draw,
   .update = DetailsScreen_update,
};
