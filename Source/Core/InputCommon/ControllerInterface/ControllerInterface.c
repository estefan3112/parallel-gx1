/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ControllerInterface/ControllerInterface.h"

#include <stdlib.h>
#include <string.h>

#include "Common/CallGate.h"
#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/HW/WiimoteReal/WiimoteRealC.h"

#if defined(_MSC_VER)
#define CIFACE_THREAD_LOCAL __declspec(thread)
#else
#define CIFACE_THREAD_LOCAL __thread
#endif

/* The devices, sorted by priority. Never changed once published: a writer copies it, edits the
 * copy and swaps it in, and the old one is freed once no reader is inside. Each device in a list
 * is held by a reference of the list's. */
typedef struct device_list
{
   quiesce_node_t node; /* first: the free callback casts it back */
   unsigned count;
   ciface_device_t *devices[CIFACE_MAX_DEVICES];
} device_list_t;

struct ciface_hook
{
   quiesce_node_t node; /* first: the free callback casts it back */
   void (*callback)(void *user);
   void *user;
   call_gate_t gate;
};

/* The most devices-changed callbacks at once: one for each input config */
#define MAX_HOOKS 16

static retro_atomic_ptr_t s_device_list;
static retro_atomic_int_t s_is_init;
/* Populations in progress on any thread; the last to finish runs the callbacks. */
static retro_atomic_int_t s_populating_devices_counter;
static retro_atomic_ptr_t s_hooks[MAX_HOOKS];
static quiesce_t s_hook_quiesce;

/* Whether this thread is updating the devices' input: a device added or removed then could
 * deadlock against another thread doing the same */
static CIFACE_THREAD_LOCAL int s_is_updating_devices;

/* The current list, or null for none. Only inside the input quiesce. */
static const device_list_t *peek_devices(void)
{
   return (const device_list_t *)retro_atomic_load_acquire_ptr(&s_device_list);
}

static void free_device_list(quiesce_node_t *node)
{
   device_list_t *const list = (device_list_t *)node;
   unsigned i;
   for (i = 0; i < list->count; i++)
      ciface_device_release(list->devices[i]);
   free(list);
}

/* Swaps in edit's result, made from a copy of the current devices. edit returns false to leave
 * the list as it is; it may run more than once if another thread swaps in a list meanwhile.
 * Returns whether a list was swapped in. A device edit puts in takes a reference for the list;
 * one it takes out has the list's reference released. */
static bool edit_devices(bool (*edit)(device_list_t *list, void *context), void *context)
{
   bool swapped = false;
   quiesce_enter(ciface_input_quiesce());
   for (;;)
   {
      void *const cur = retro_atomic_load_acquire_ptr(&s_device_list);
      device_list_t *const next = (device_list_t *)calloc(1, sizeof(*next));
      if (!next)
         abort();
      if (cur)
      {
         const device_list_t *const current = (const device_list_t *)cur;
         unsigned i;
         next->count = current->count;
         for (i = 0; i < next->count; i++)
         {
            next->devices[i] = current->devices[i];
            ciface_device_add_ref(next->devices[i]);
         }
      }
      if (!edit(next, context))
      {
         free_device_list(&next->node);
         break;
      }
      if (retro_atomic_cas_ptr(&s_device_list, cur, next))
      {
         if (cur)
            quiesce_retire(ciface_input_quiesce(), &((device_list_t *)cur)->node, free_device_list);
         swapped = true;
         break;
      }
      free_device_list(&next->node);
   }
   quiesce_exit(ciface_input_quiesce());
   return swapped;
}

static void invoke_devices_changed_callbacks(void)
{
   unsigned i;
   quiesce_enter(&s_hook_quiesce);
   for (i = 0; i < MAX_HOOKS; i++)
   {
      ciface_hook_t *const hook = (ciface_hook_t *)retro_atomic_load_acquire_ptr(&s_hooks[i]);
      call_gate_frame_t frame;
      if (!hook || !call_gate_enter(&hook->gate, &frame))
         continue;
      hook->callback(hook->user);
      call_gate_exit(&hook->gate, &frame);
   }
   quiesce_exit(&s_hook_quiesce);
}

ciface_hook_t *ciface_register_devices_changed(void (*callback)(void *user), void *user)
{
   ciface_hook_t *const hook = (ciface_hook_t *)calloc(1, sizeof(*hook));
   unsigned i;
   if (!hook)
      return NULL;
   hook->callback = callback;
   hook->user = user;
   for (i = 0; i < MAX_HOOKS; i++)
   {
      if (retro_atomic_cas_ptr(&s_hooks[i], NULL, hook))
         return hook;
   }
   free(hook);
   return NULL;
}

static void free_hook(quiesce_node_t *node)
{
   free(node);
}

void ciface_unregister_devices_changed(ciface_hook_t *hook)
{
   unsigned i;
   if (!hook)
      return;
   for (i = 0; i < MAX_HOOKS; i++)
   {
      if (retro_atomic_cas_ptr(&s_hooks[i], hook, NULL))
         break;
   }
   call_gate_close(&hook->gate);
   quiesce_retire(&s_hook_quiesce, &hook->node, free_hook);
}

bool ciface_is_init(void)
{
   return retro_atomic_load_acquire_int(&s_is_init) != 0;
}

void ciface_initialize(void)
{
   bool devices_empty;
   const device_list_t *list;
   if (ciface_is_init())
      return;

   retro_atomic_store_release_int(&s_populating_devices_counter, 1);

   /* Don't allow backends to add devices before the first refresh as they would be cleaned
    * there. */
   retro_atomic_store_release_int(&s_is_init, 1);

   ciface_refresh_devices();

   quiesce_enter(ciface_input_quiesce());
   list = peek_devices();
   devices_empty = !list || list->count == 0;
   quiesce_exit(ciface_input_quiesce());

   if (retro_atomic_fetch_sub_int(&s_populating_devices_counter, 1) == 1 && !devices_empty)
      invoke_devices_changed_callbacks();
}

static bool clear_edit(device_list_t *list, void *context)
{
   unsigned d;
   (void)context;
   if (list->count == 0)
      return false;

   for (d = 0; d < list->count; d++)
   {
      /* Set outputs to zero before destroying the device */
      ciface_device_t *const device = list->devices[d];
      int i;
      for (i = 0; i < device->num_outputs; i++)
         device->outputs[i]->set_state(device->outputs[i], 0);
   }

   /* Devices could still be alive after this as bound controls may still hold them. The
    * callbacks run after this should always clean all of them (they need to). */
   for (d = 0; d < list->count; d++)
      ciface_device_release(list->devices[d]);
   list->count = 0;
   return true;
}

static void clear_devices(void)
{
   if (edit_devices(clear_edit, NULL))
      invoke_devices_changed_callbacks();
}

void ciface_refresh_devices(void)
{
   if (!ciface_is_init())
      return;

   /* Backends with a hotplug thread may add or remove devices meanwhile; every change is one swap
    * of the whole list, so each lands complete, before or after this refresh's. */
   retro_atomic_fetch_add_int(&s_populating_devices_counter, 1);

   /* Make sure the devices are released before repopulating. */
   clear_devices();

   /* Some backends populate asynchronously, through their own ciface_platform_populate_devices.
    * One that adds a device meant to be the default should not, so the controllers' default
    * config finds it. */
   wiimote_real_populate_devices();

   if (retro_atomic_fetch_sub_int(&s_populating_devices_counter, 1) == 1)
      invoke_devices_changed_callbacks();
}

void ciface_platform_populate_devices(void (*populate)(void))
{
   if (!ciface_is_init())
      return;

   retro_atomic_fetch_add_int(&s_populating_devices_counter, 1);

   populate();

   if (retro_atomic_fetch_sub_int(&s_populating_devices_counter, 1) == 1)
      invoke_devices_changed_callbacks();
}

/* Remove all devices and call library cleanup functions */
void ciface_shutdown(void)
{
   if (!ciface_is_init())
      return;

   /* Prevent additional devices from being added during shutdown. */
   retro_atomic_store_release_int(&s_is_init, 0);
   /* Additional safety measure to avoid the devices-changed callbacks */
   retro_atomic_store_release_int(&s_populating_devices_counter, 1);

   /* Update control references so the devices are freed up before the backends shut down. */
   clear_devices();

   /* Make sure no devices had been added in the time between a backend checking the init flag
    * and it being cleared. Backends shut down elsewhere could still add one after this, but the
    * chances of that are basically zero. */
   clear_devices();
}

/* Devices shouldn't be added or removed within input update calls: there is a risk of deadlock
 * if another thread was already here */
static void check_not_updating(const char *what, int line)
{
   if (!s_is_updating_devices)
      return;
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_CONTROLLERINTERFACE, __FILE__, line,
                         "An error occurred.\n\nDevices shouldn't be %s within input update "
                         "calls, there is a risk of deadlock if another thread was already "
                         "here\n\n  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
                         "Ignore and continue?",
                         what, "!tls_is_updating_devices", __FILE__, line, "check_not_updating"))
      Crash();
}

typedef struct add_context
{
   ciface_device_t *device;
   bool added;
} add_context_t;

static bool is_id_in_use(const device_list_t *list, const ciface_device_t *device, int id)
{
   unsigned i;
   for (i = 0; i < list->count; i++)
   {
      const ciface_device_t *const d = list->devices[i];
      if (!strcmp(d->source, device->source) && !strcmp(d->name, device->name) && d->id == id)
         return true;
   }
   return false;
}

static bool add_edit(device_list_t *list, void *context)
{
   add_context_t *const add = (add_context_t *)context;
   ciface_device_t *const device = add->device;
   int id = 0;
   unsigned slot;
   unsigned i;

   add->added = false;
   if (list->count == CIFACE_MAX_DEVICES)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_CONTROLLERINTERFACE, __FILE__, __LINE__,
                 "Too many input devices");
      return false;
   }

   /* Find the first available ID to use. */
   while (is_id_in_use(list, device, id))
      ++id;
   device->id = id;

   /* The order devices are added in can't be controlled, but it must be consistent, with the
    * same one first where present, as a defaulted controller profile takes the first device as
    * its default. So it goes after every device of its sort priority or above. */
   slot = list->count;
   while (slot > 0 && list->devices[slot - 1]->sort_priority < device->sort_priority)
      slot--;
   for (i = list->count; i > slot; i--)
      list->devices[i] = list->devices[i - 1];
   ciface_device_add_ref(device);
   list->devices[slot] = device;
   list->count++;
   add->added = true;
   return true;
}

bool ciface_add_device(ciface_device_t *device)
{
   add_context_t add;

   /* If we are shutdown (or in process of shutting down) ignore this request: */
   if (!ciface_is_init())
   {
      ciface_device_release(device);
      return false;
   }

   check_not_updating("added", __LINE__);

   add.device = device;
   add.added = false;
   edit_devices(add_edit, &add);
   if (!add.added)
   {
      ciface_device_release(device);
      return false;
   }
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CONTROLLERINTERFACE, __FILE__, __LINE__,
              "Added device: %s/%d/%s", device->source, device->id, device->name);
   /* the list holds it now */
   ciface_device_release(device);

   if (!retro_atomic_load_acquire_int(&s_populating_devices_counter))
      invoke_devices_changed_callbacks();
   return true;
}

typedef struct remove_context
{
   bool (*should_remove)(const ciface_device_t *device, void *context);
   void *context;
} remove_context_t;

static bool remove_edit(device_list_t *list, void *context)
{
   const remove_context_t *const remove = (const remove_context_t *)context;
   unsigned kept = 0;
   unsigned i;
   bool removed;
   for (i = 0; i < list->count; i++)
   {
      ciface_device_t *const dev = list->devices[i];
      if (remove->should_remove(dev, remove->context))
      {
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CONTROLLERINTERFACE, __FILE__, __LINE__,
                    "Removed device: %s/%d/%s", dev->source, dev->id, dev->name);
         ciface_device_release(dev);
      }
      else
         list->devices[kept++] = dev;
   }
   removed = kept != list->count;
   list->count = kept;
   return removed;
}

void ciface_remove_device(bool (*should_remove)(const ciface_device_t *device, void *context),
                          void *context, bool force_devices_release)
{
   remove_context_t remove;

   /* If we are shutdown (or in process of shutting down) ignore this request: */
   if (!ciface_is_init())
      return;

   check_not_updating("removed", __LINE__);

   remove.should_remove = should_remove;
   remove.context = context;
   if (edit_devices(remove_edit, &remove) &&
       (!retro_atomic_load_acquire_int(&s_populating_devices_counter) || force_devices_release))
      invoke_devices_changed_callbacks();
}

/* The devices that asked to be removed, each held by a reference so none is freed and its address
 * reused before the removal */
typedef struct devices_to_remove
{
   ciface_device_t *devices[CIFACE_MAX_DEVICES];
   unsigned count;
} devices_to_remove_t;

/* Whether the device is among those that asked to be removed: the context */
static bool is_device_to_remove(const ciface_device_t *device, void *context)
{
   const devices_to_remove_t *const to_remove = (const devices_to_remove_t *)context;
   unsigned i;
   for (i = 0; i < to_remove->count; i++)
   {
      if (to_remove->devices[i] == device)
         return true;
   }
   return false;
}

/* Update input for all devices. */
void ciface_update_input(void)
{
   devices_to_remove_t to_remove;
   const device_list_t *list;
   unsigned i;

   if (!ciface_is_init())
   {
      /* This should never happen */
      if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                            "An error occurred.\n\n  Condition: %s\n  File: %s\n  Line: %d\n"
                            "  Function: %s\n\nIgnore and continue?",
                            "ciface_is_init()", __FILE__, __LINE__, "ciface_update_input"))
         Crash();
      return;
   }

   /* The devices to remove are collected with references of their own: if somebody else removed
    * them meanwhile, they are simply not in the list any more. */
   to_remove.count = 0;

   quiesce_enter(ciface_input_quiesce());
   s_is_updating_devices = 1;
   list = peek_devices();
   for (i = 0; list && i < list->count; i++)
   {
      ciface_device_t *const d = list->devices[i];
      /* Every device is updated, even one no binding refers to: a few device types could break
       * otherwise */
      if (d->ops->update_input && d->ops->update_input(d) == CIFACE_DEVICE_REMOVE)
      {
         ciface_device_add_ref(d);
         to_remove.devices[to_remove.count++] = d;
      }
   }
   s_is_updating_devices = 0;
   quiesce_exit(ciface_input_quiesce());

   if (to_remove.count > 0)
   {
      ciface_remove_device(is_device_to_remove, &to_remove, false);
      for (i = 0; i < to_remove.count; i++)
         ciface_device_release(to_remove.devices[i]);
   }
}

void ciface_for_each_device(void (*fn)(ciface_device_t *device, void *ctx), void *ctx)
{
   const device_list_t *list;
   unsigned i;
   quiesce_enter(ciface_input_quiesce());
   list = peek_devices();
   for (i = 0; list && i < list->count; i++)
      fn(list->devices[i], ctx);
   quiesce_exit(ciface_input_quiesce());
}

ciface_device_t *ciface_find_device(const ciface_device_qualifier_t *qualifier)
{
   ciface_device_t *found = NULL;
   const device_list_t *list;
   unsigned i;
   quiesce_enter(ciface_input_quiesce());
   list = peek_devices();
   for (i = 0; list && i < list->count; i++)
   {
      if (ciface_qualifier_matches(qualifier, list->devices[i]))
      {
         found = list->devices[i];
         ciface_device_add_ref(found);
         break;
      }
   }
   quiesce_exit(ciface_input_quiesce());
   return found;
}

bool ciface_get_default_device(ciface_device_qualifier_t *qualifier)
{
   bool found = false;
   const device_list_t *list;
   quiesce_enter(ciface_input_quiesce());
   list = peek_devices();
   /* Devices are already sorted by priority */
   if (list && list->count != 0 && list->devices[0]->sort_priority >= 0)
   {
      ciface_qualifier_from_device(qualifier, list->devices[0]);
      found = true;
   }
   quiesce_exit(ciface_input_quiesce());
   return found;
}

bool ciface_has_connected_device(const ciface_device_qualifier_t *qualifier)
{
   ciface_device_t *const device = ciface_find_device(qualifier);
   if (!device)
      return false;
   ciface_device_release(device);
   return true;
}
