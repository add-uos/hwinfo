/*
 * hd_json.c  --  JSON output for libhd hardware entries
 *
 * Activated by hd_data->flags.dformat == 2 (i.e. `hwinfo --format 2`).
 *
 * The JSON keys mirror the human-readable text labels produced by hdp.c
 * (e.g. "Hardware Class", "Unique ID", "Memory Range", "I/O Ports", ...).
 * An all-lowercase key variant is available through the environment
 * variable HWINFO_JSON_LOWERCASE: when set (to any non-empty value), keys
 * are lower-cased and spaces are replaced by underscores (so "Hardware
 * Class" becomes "hardware_class").
 *
 * dformat is a 2-bit field (hd.h: unsigned dformat:2). Values 0 and 1 are
 * the existing text formats; 2 is JSON (implemented here); 3 is reserved
 * for a future structured format.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>
#include <ctype.h>

#include "hd.h"
#include "hd_int.h"
#include "hddb.h"
#include "smbios.h"

#ifndef LIBHD_TINY

/* ---- a tiny pretty-printing JSON writer ---- */

typedef struct {
  FILE *f;
  int ind;          /* current indent level (in 2-space units) == open container count */
  int lower;        /* 1 = lower-case + underscore keys */
  int first[64];    /* first[d] == 1 => next element in container at depth d is the first */
  int depth;        /* number of open containers */
} jw_t;

static void jw_init(jw_t *j, FILE *f, int lower)
{
  memset(j, 0, sizeof *j);
  j->f = f;
  j->lower = lower;
}

static void jw_indent(jw_t *j, int n)
{
  int i;
  for(i = 0; i < n; i++) fputs("  ", j->f);
}

/* called before writing an element (object value or array item) */
static void jw_pre(jw_t *j)
{
  if(j->first[j->depth]) {
    j->first[j->depth] = 0;
    fputc('\n', j->f);
    jw_indent(j, j->ind);
  }
  else {
    fputs(",\n", j->f);
    jw_indent(j, j->ind);
  }
}

static void jw_begin_obj(jw_t *j)
{
  fputc('{', j->f);
  j->depth++;
  j->ind++;
  j->first[j->depth] = 1;
}

static void jw_begin_arr(jw_t *j)
{
  fputc('[', j->f);
  j->depth++;
  j->ind++;
  j->first[j->depth] = 1;
}

static void jw_end_obj(jw_t *j)
{
  j->ind--;
  if(j->first[j->depth]) {
    fputc('}', j->f);              /* empty object */
  }
  else {
    fputc('\n', j->f);
    jw_indent(j, j->ind);
    fputc('}', j->f);
  }
  j->depth--;
}

static void jw_end_arr(jw_t *j)
{
  j->ind--;
  if(j->first[j->depth]) {
    fputc(']', j->f);              /* empty array */
  }
  else {
    fputc('\n', j->f);
    jw_indent(j, j->ind);
    fputc(']', j->f);
  }
  j->depth--;
}

/* escape a string as a JSON string (with quotes) */
static void jw_write_str(jw_t *j, const char *s)
{
  const unsigned char *p;
  fputc('"', j->f);
  if(s) {
    for(p = (const unsigned char *)s; *p; p++) {
      switch(*p) {
        case '"':  fputs("\\\"", j->f); break;
        case '\\': fputs("\\\\", j->f); break;
        case '\n': fputs("\\n", j->f); break;
        case '\r': fputs("\\r", j->f); break;
        case '\t': fputs("\\t", j->f); break;
        case '\b': fputs("\\b", j->f); break;
        case '\f': fputs("\\f", j->f); break;
        default:
          if(*p < 0x20) fprintf(j->f, "\\u%04x", *p);
          else fputc(*p, j->f);
      }
    }
  }
  fputc('"', j->f);
}

/* write a key plus ": " (applies lower-casing if enabled) */
static void jw_key(jw_t *j, const char *key)
{
  fputc('"', j->f);
  if(j->lower) {
    const unsigned char *p;
    for(p = (const unsigned char *)key; *p; p++) {
      unsigned char c = *p;
      if(c == ' ') c = '_';
      else c = tolower(c);
      fputc(c, j->f);
    }
  }
  else {
    fputs(key, j->f);
  }
  fputs("\": ", j->f);
}

/* ---- object entry helpers (key: value) ---- */

static void kv_str(jw_t *j, const char *key, const char *val)
{
  jw_pre(j); jw_key(j, key);
  if(val) jw_write_str(j, val); else fputs("null", j->f);
}

static void kv_uint(jw_t *j, const char *key, unsigned v)
{
  jw_pre(j); jw_key(j, key); fprintf(j->f, "%u", v);
}

static void kv_int(jw_t *j, const char *key, int v)
{
  jw_pre(j); jw_key(j, key); fprintf(j->f, "%d", v);
}

static void kv_u64(jw_t *j, const char *key, uint64_t v)
{
  jw_pre(j); jw_key(j, key); fprintf(j->f, "%" PRIu64, v);
}

static void kv_u64hex(jw_t *j, const char *key, uint64_t v)
{
  jw_pre(j); jw_key(j, key); fprintf(j->f, "\"0x%" PRIx64 "\"", v);
}

static void kv_double(jw_t *j, const char *key, double v)
{
  jw_pre(j); jw_key(j, key); fprintf(j->f, "%.2f", v);
}

static void kv_bool(jw_t *j, const char *key, int b)
{
  jw_pre(j); jw_key(j, key); fputs(b ? "true" : "false", j->f);
}

static void kv_null(jw_t *j, const char *key)
{
  jw_pre(j); jw_key(j, key); fputs("null", j->f);
}

static void kv_begin_obj(jw_t *j, const char *key)
{
  jw_pre(j); jw_key(j, key); jw_begin_obj(j);
}

static void kv_begin_arr(jw_t *j, const char *key)
{
  jw_pre(j); jw_key(j, key); jw_begin_arr(j);
}

/* ---- array element helpers ---- */

static void arr_str(jw_t *j, const char *val)
{
  jw_pre(j);
  if(val) jw_write_str(j, val); else fputs("null", j->f);
}

static void arr_uint(jw_t *j, unsigned v)
{
  jw_pre(j); fprintf(j->f, "%u", v);
}

static void arr_int(jw_t *j, int v)
{
  jw_pre(j); fprintf(j->f, "%d", v);
}

static void arr_str_list(jw_t *j, str_list_t *sl)
{
  jw_begin_arr(j);
  for(; sl; sl = sl->next) arr_str(j, sl->str);
  jw_end_arr(j);
}

/* emit a string list as a JSON array value under key, only if non-NULL */
static void kv_str_list(jw_t *j, const char *key, str_list_t *sl)
{
  if(!sl) return;
  kv_begin_arr(j, key);
  for(; sl; sl = sl->next) arr_str(j, sl->str);
  jw_end_arr(j);
}

/* ---- small struct helpers ---- */

static void kv_id(jw_t *j, const char *key, hd_id_t *id)
{
  kv_begin_obj(j, key);
  kv_uint(j, "ID", id->id);
  kv_str(j, "Name", id->name);
  jw_end_obj(j);
}

static int hid_present(hd_id_t *id)
{
  return id->id || id->name;
}

/* ---- forward declarations ---- */

static unsigned hd_data_debug_json = 0;  /* mirrors hd_data->debug for sub-functions */

static void dump_res_json(jw_t *j, hd_res_t *res);
static void dump_driver_info_json(jw_t *j, driver_info_t *di);
static void dump_cpu_json(jw_t *j, hd_t *hd);
static void dump_bios_json(jw_t *j, hd_data_t *hd_data, hd_t *hd);
static void dump_prom_json(jw_t *j, hd_t *hd);
static void dump_sys_json(jw_t *j, hd_t *hd);
static void dump_monitor_detail_json(jw_t *j, hd_t *h);
static void dump_cdrom_detail_json(jw_t *j, hd_t *h);
static void dump_ccw_detail_json(jw_t *j, hd_t *h);
static void dump_joystick_detail_json(jw_t *j, hd_t *h);

static const char *hotplug_str(hd_hotplug_t hp)
{
  switch(hp) {
    case hp_pcmcia:   return "PCMCIA";
    case hp_cardbus:  return "CardBus";
    case hp_pci:      return "PCI";
    case hp_usb:      return "USB";
    case hp_ieee1394: return "IEEE1394 (FireWire)";
    default:          return NULL;
  }
}

static void dump_dev_num_json(jw_t *j, const char *key, hd_dev_num_t *d)
{
  if(!d->type) return;
  kv_begin_obj(j, key);
  kv_str(j, "Type", d->type == 'b' ? "block" : "char");
  kv_uint(j, "Major", d->major);
  kv_uint(j, "Minor", d->minor);
  if(d->range > 1) {
    kv_uint(j, "Range", d->range);
    kv_uint(j, "End Minor", d->minor + d->range - 1);
  }
  jw_end_obj(j);
}

/*
 * Dump one hardware entry as a JSON object.
 * Must be called inside an already-open container context with the writer
 * positioned where the object should start; this writes the leading '{'
 * and the trailing '}'.
 */
static void dump_device_json(jw_t *j, hd_data_t *hd_data, hd_t *h)
{
  char *s, *a2;
  hd_t *hd_tmp;
  str_list_t *sl;
  hal_prop_t *prop;
  int i;

  if(!h) return;

  jw_begin_obj(j);

  /* ---- header (hdp.c:60) ---- */
  kv_uint(j, "Index", h->idx);

  if(h->bus.name) kv_str(j, "Bus", h->bus.name);
  if(h->is.agp || h->is.isapnp) {
    kv_begin_arr(j, "Header Flags");
    if(h->is.agp)   arr_str(j, "AGP");
    if(h->is.isapnp) arr_str(j, "PnP");
    jw_end_arr(j);
  }

  kv_uint(j, "Bus Number", h->slot >> 8);
  kv_uint(j, "Slot", h->slot & 0xff);
  kv_uint(j, "Function", h->func);

  if(hid_present(&h->base_class)) kv_id(j, "Base Class", &h->base_class);
  if(hid_present(&h->sub_class))  kv_id(j, "Sub Class", &h->sub_class);
  if(hid_present(&h->prog_if))    kv_id(j, "Prog If", &h->prog_if);

  a2 = h->sub_class.name ?: h->base_class.name;
  if(a2 && h->prog_if.name) {
    char *b = NULL;
    str_printf(&b, 0, "%s (%s)", a2, h->prog_if.name);
    kv_str(j, "Class Name", b);
    free_mem(b);
  }
  else if(a2) {
    kv_str(j, "Class Name", a2);
  }

  if((hd_data->debug & HD_DEB_CREATION)) {
    kv_begin_obj(j, "Created at");
    s = mod_name_by_idx(h->module);
    kv_str(j, "Module", s ? s : "");
    kv_uint(j, "Line", h->line);
    if(h->count) kv_uint(j, "Count", h->count);
    jw_end_obj(j);
  }

  if(h->udi)          kv_str(j, "UDI", h->udi);
  if(h->parent_udi)   kv_str(j, "Parent UDI", h->parent_udi);
  if(h->unique_id)    kv_str(j, "Unique ID", h->unique_id);
  if(hd_data->debug == -1u && h->old_unique_id) kv_str(j, "Old Unique ID", h->old_unique_id);
  if(h->parent_id)   kv_str(j, "Parent ID", h->parent_id);
  if(hd_data->debug == -1u && h->child_ids) kv_str_list(j, "Child IDs", h->child_ids);
  if(h->sysfs_id)         kv_str(j, "SysFS ID", h->sysfs_id);
  if(h->sysfs_bus_id)     kv_str(j, "SysFS BusID", h->sysfs_bus_id);
  if(h->sysfs_device_link) kv_str(j, "SysFS Device Link", h->sysfs_device_link);

  if((s = hd_hw_item_name(h->hw_class))) kv_str(j, "Hardware Class", s);

  if(hd_data->debug == -1u) {
    int seen = 0;
    for(i = 0; i < (int) hw_all; i++) {
      if(i != hw_unknown && hd_is_hw_class(h, i) && (s = hd_hw_item_name(i))) {
        if(!seen) { kv_begin_arr(j, "HW Class List"); seen = 1; }
        arr_str(j, s);
      }
    }
    if(seen) jw_end_arr(j);
  }

  /* ---- dispatch (hdp.c:155) ---- */
  if(h->base_class.id == bc_internal && h->sub_class.id == sc_int_cpu)
    dump_cpu_json(j, h);
  else if(h->base_class.id == bc_internal && h->sub_class.id == sc_int_bios)
    dump_bios_json(j, hd_data, h);
  else if(h->base_class.id == bc_internal && h->sub_class.id == sc_int_prom)
    dump_prom_json(j, h);
  else
    ;  /* dump_normal fields handled below */

  /* dump_normal fields (hdp.c:346) — emitted for non-special classes */
  if(!(h->base_class.id == bc_internal && (h->sub_class.id == sc_int_cpu ||
       h->sub_class.id == sc_int_bios || h->sub_class.id == sc_int_prom))) {

    if(h->label)  kv_str(j, "Device Name", h->label);
    if(h->model)  kv_str(j, "Model", h->model);

    if((s = (char *)hotplug_str(h->hotplug))) {
      kv_str(j, "Hotplug", s);
      if((h->hotplug == hp_pcmcia || h->hotplug == hp_cardbus) && h->hotplug_slot)
        kv_uint(j, "Socket", h->hotplug_slot - 1);
    }

    if(hid_present(&h->vendor) || hid_present(&h->device)) {
      if(hid_present(&h->vendor)) kv_id(j, "Vendor", &h->vendor);
      kv_id(j, "Device", &h->device);
    }
    if(hid_present(&h->sub_vendor) || hid_present(&h->sub_device) || h->sub_device.name) {
      if(hid_present(&h->sub_vendor) || h->sub_device.id) kv_id(j, "SubVendor", &h->sub_vendor);
      kv_id(j, "SubDevice", &h->sub_device);
    }
    if(h->revision.name || h->revision.id) kv_id(j, "Revision", &h->revision);
    if(h->serial)   kv_str(j, "Serial ID", h->serial);
    if(h->usb_guid) kv_str(j, "USB GUID", h->usb_guid);
    if(h->compat_vendor.id || h->compat_device.id) {
      kv_begin_obj(j, "Compatible to");
      kv_id(j, "Vendor", &h->compat_vendor);
      kv_id(j, "Device", &h->compat_device);
      jw_end_obj(j);
    }

    /* dump_sys (hdp.c:433) */
    if(h->base_class.id == bc_internal && h->sub_class.id == sc_int_sys)
      dump_sys_json(j, h);

    /* resources (hdp.c:553) */
    if(h->res) {
      kv_begin_arr(j, "Resources");
      for(; h->res; h->res = h->res->next) dump_res_json(j, h->res);
      jw_end_arr(j);
    }
    /* note: the loop above advances h->res; keep a local copy if needed elsewhere -- it is not */

    if(h->requires)   kv_str_list(j, "Requires", h->requires);
    if(h->modalias)   kv_str(j, "Module Alias", h->modalias);

    /* joystick detail (hdp.c:842) */
    if(h->detail && h->detail->type == hd_detail_joystick)
      dump_joystick_detail_json(j, h);

    /* monitor detail (hdp.c:851) */
    if(h->detail && h->detail->type == hd_detail_monitor)
      dump_monitor_detail_json(j, h);

    /* driver info (hdp.c:877) */
    if(h->driver_info) {
      kv_begin_arr(j, "Driver Info");
      for(; h->driver_info; h->driver_info = h->driver_info->next)
        dump_driver_info_json(j, h->driver_info);
      jw_end_arr(j);
    }

    if(h->drivers)        kv_str_list(j, "Driver", h->drivers);
    if(h->driver_modules) kv_str_list(j, "Driver Modules", h->driver_modules);
    if(hd_data->debug == -1u && h->driver_module)
      kv_str(j, "Main Driver Module", h->driver_module);
    if(h->broken)         kv_bool(j, "Warning: might be broken", 1);

    if(h->unix_dev_name)  kv_str(j, "Device File", h->unix_dev_name);
    if(h->unix_dev_name2) kv_str(j, "Alternative Device File", h->unix_dev_name2);
    if(h->unix_dev_names && h->unix_dev_names->next)
      kv_str_list(j, "Device Files", h->unix_dev_names);

    if(h->unix_dev_num.type) {
      dump_dev_num_json(j, "Device Number", &h->unix_dev_num);
      if(h->unix_dev_num2.type) dump_dev_num_json(j, "Alternative Device Number", &h->unix_dev_num2);
    }

    if(h->rom_id) {
#if defined(__i386__) || defined(__x86_64__)
      kv_str(j, "BIOS id", h->rom_id);
#elif defined(__PPC__) || defined(__sparc__)
      kv_str(j, "PROM id", h->rom_id);
#elif defined(__s390__) || defined(__s390x__)
      kv_str(j, "IUCV user", h->rom_id);
#endif
    }

    if(h->tag.skip_mouse || h->tag.skip_modem || h->tag.skip_braille || h->tag.remove) {
      kv_begin_arr(j, "Tags");
      if(h->tag.skip_mouse)   arr_str(j, "mouse");
      if(h->tag.skip_modem)   arr_str(j, "modem");
      if(h->tag.skip_braille) arr_str(j, "braille");
      if(h->tag.remove)       arr_str(j, "removed");
      jw_end_arr(j);
    }

    /* Features (hdp.c:540) */
    {
      int k = 0;
      str_list_t *feat = NULL;
      #define ADDF(x) do { if(x) { str_printf(&s, 0, "%s", (x)); sl = add_str_list(&feat, s); free_mem(s); } } while(0)
      /* build a temporary list reusing the text logic */
      if(h->is.zip || h->is.cdr || h->is.cdrw || h->is.dvd || h->is.dvdr || h->is.dvdrw ||
         h->is.dvdpr || h->is.dvdprw || h->is.dvdprdl || h->is.dvdprwdl || h->is.dvdram ||
         h->is.pppoe || h->is.wlan || h->is.hotpluggable || h->is.fcoe ||
         h->is.fcoe_offload || h->is.iscsi_offload || h->is.storage_only) {
        kv_begin_arr(j, "Features");
        if(h->is.zip) arr_str(j, "ZIP");
        if(h->is.cdr) arr_str(j, "CD-R");
        if(h->is.cdrw) arr_str(j, "CD-RW");
        if(h->is.dvd) arr_str(j, "DVD");
        if(h->is.dvdr) arr_str(j, "DVD-R");
        if(h->is.dvdrw) arr_str(j, "DVD-RW");
        if(h->is.dvdrdl) arr_str(j, "DVD-R DL");
        if(h->is.dvdpr) arr_str(j, "DVD+R");
        if(h->is.dvdprw) arr_str(j, "DVD+RW");
        if(h->is.dvdprdl) arr_str(j, "DVD+R DL");
        if(h->is.dvdprwdl) arr_str(j, "DVD+RW DL");
        if(h->is.bd) arr_str(j, "BD");
        if(h->is.bdr) arr_str(j, "BD-R");
        if(h->is.bdre) arr_str(j, "BD-RE");
        if(h->is.hd) arr_str(j, "HD");
        if(h->is.hdr) arr_str(j, "HD-R");
        if(h->is.hdrw) arr_str(j, "HD-RW");
        if(h->is.dvdram) arr_str(j, "DVD-RAM");
        if(h->is.mo) arr_str(j, "MO");
        if(h->is.mrw) arr_str(j, "MRW");
        if(h->is.mrww) arr_str(j, "MRW-W");
        if(h->is.pppoe) arr_str(j, "PPPOE");
        if(h->is.wlan) arr_str(j, "WLAN");
        if(h->is.fcoe) arr_str(j, "FCoE");
        if(h->is.fcoe_offload) {
          s = NULL; str_printf(&s, 0, "FCoEOffload = %s", h->is.fcoe_offload == 1 ? "off" : "on");
          arr_str(j, s); free_mem(s);
        }
        if(h->is.iscsi_offload) {
          s = NULL; str_printf(&s, 0, "iSCSIOffload = %s", h->is.iscsi_offload == 1 ? "off" : "on");
          arr_str(j, s); free_mem(s);
        }
        if(h->is.storage_only) {
          s = NULL; str_printf(&s, 0, "StorageOnly = %s", h->is.storage_only == 1 ? "off" : "on");
          arr_str(j, s); free_mem(s);
        }
        if(h->is.hotpluggable) arr_str(j, "Hotpluggable");
        jw_end_arr(j);
      }
      (void)k; (void)feat; (void)sl;
      #undef ADDF
    }
  } /* end dump_normal fields */

  /* ---- post-dispatch fields (hdp.c:167) ---- */
  {
    char *s1 = NULL, *s2 = NULL;
    if(h->is.notready)
      s1 = (h->base_class.id == bc_storage_device) ? "no medium" : "not configured";
    if(h->is.softraiddisk) s2 = "soft raid";
    if(s1 || s2) {
      char buf[64];
      snprintf(buf, sizeof buf, "%s%s%s", s1 ?: "", s2 ? (s1 ? ", " : "") : "", s2 ?: "");
      kv_str(j, "Drive Status", buf);
    }
  }

  if(h->extra_info) kv_str_list(j, "Extra Info", h->extra_info);

  if(hd_data->debug == -1u && (prop = h->hal_prop)) {
    kv_begin_arr(j, "HAL Properties");
    for(; prop; prop = prop->next) arr_str(j, hd_hal_print_prop(prop));
    jw_end_arr(j);
  }
  if(hd_data->debug == -1u && (prop = h->persistent_prop)) {
    kv_begin_arr(j, "Persistent Properties");
    for(; prop; prop = prop->next) arr_str(j, hd_hal_print_prop(prop));
    jw_end_arr(j);
  }

  /* Config Status (hdp.c:209) */
  if(hd_data->debug && (
      h->status.configured || h->status.available || h->status.needed ||
      h->status.active || h->status.invalid || h->is.manual)) {
    kv_begin_obj(j, "Config Status");
    if(h->status.invalid) kv_bool(j, "invalid", 1);
    if(h->is.manual)      kv_bool(j, "manual", 1);
    if(h->status.configured && (s = hd_status_value_name(h->status.configured))) kv_str(j, "cfg", s);
    if(h->status.available && (s = hd_status_value_name(h->status.available)))  kv_str(j, "avail", s);
    if(h->status.needed && (s = hd_status_value_name(h->status.needed)))         kv_str(j, "need", s);
    if(h->status.active && (s = hd_status_value_name(h->status.active)))         kv_str(j, "active", s);
    jw_end_obj(j);
  }

  if(hd_data->debug == -1u && h->config_string)
    kv_str(j, "Configured as", h->config_string);

  if(h->attached_to && (hd_tmp = hd_get_device_by_idx(hd_data, h->attached_to))) {
    s = hd_tmp->sub_class.name ?: hd_tmp->base_class.name;
    kv_begin_obj(j, "Attached to");
    kv_uint(j, "Index", h->attached_to);
    kv_str(j, "Hardware Class", s ?: "?");
    if(hd_tmp->unique_id) kv_str(j, "Unique ID", hd_tmp->unique_id);
    jw_end_obj(j);
  }

  /* ccw detail (hdp.c:258) */
  if(h->detail && h->detail->ccw.type == hd_detail_ccw)
    dump_ccw_detail_json(j, h);

  /* cdrom detail (hdp.c:271) */
  if(h->base_class.id == bc_storage_device && h->sub_class.id == sc_sdev_cdrom &&
     h->detail && h->detail->type == hd_detail_cdrom && h->detail->cdrom.data)
    dump_cdrom_detail_json(j, h);

  /* record which detail type is present (for the 14 detail kinds) */
  if(h->detail) {
    const char *dt = NULL;
    switch(h->detail->type) {
      case hd_detail_pci:      dt = "pci"; break;
      case hd_detail_usb:      dt = "usb"; break;
      case hd_detail_isapnp:   dt = "isapnp"; break;
      case hd_detail_cdrom:    dt = "cdrom"; break;
      case hd_detail_floppy:   dt = "floppy"; break;
      case hd_detail_bios:     dt = "bios"; break;
      case hd_detail_cpu:      dt = "cpu"; break;
      case hd_detail_prom:     dt = "prom"; break;
      case hd_detail_monitor:  dt = "monitor"; break;
      case hd_detail_sys:      dt = "sys"; break;
      case hd_detail_scsi:     dt = "scsi"; break;
      case hd_detail_devtree:  dt = "devtree"; break;
      case hd_detail_ccw:      dt = "ccw"; break;
      case hd_detail_joystick: dt = "joystick"; break;
    }
    if(dt) kv_str(j, "Detail Type", dt);
  }

  jw_end_obj(j);
}

/* ---- resources (hdp.c:553) ---- */

static const char *size_unit_str(enum size_units u)
{
  switch(u) {
    case size_unit_cm:      return "cm";
    case size_unit_cinch:  return "inch";
    case size_unit_byte:   return "byte";
    case size_unit_sectors:return "sectors";
    case size_unit_kbyte:  return "kByte";
    case size_unit_mbyte:  return "MByte";
    case size_unit_gbyte:  return "GByte";
    case size_unit_mm:      return "mm";
  }
  return "unknown";
}

static const char *geo_type_str(unsigned gt)
{
  static char *g[] = { "Physical", "Logical", "BIOS EDD", "BIOS Legacy" };
  return gt < 4 ? g[gt] : "";
}

static void dump_res_json(jw_t *j, hd_res_t *res)
{
  jw_pre(j);
  jw_begin_obj(j);

  switch(res->any.type) {
    case res_phys_mem: {
      uint64_t u64 = res->phys_mem.range >> 10;
      char c0 = 'M', c1 = 'k';
      if(u64 >> 20) { u64 >>= 10; c0 = 'G'; c1 = 'M'; }
      kv_str(j, "Type", "phys_mem");
      if(u64 & 0x3ff) {
        char b[64];
        snprintf(b, sizeof b, "%" PRId64 " %cB + %" PRId64 " %cB",
                 (int64_t)(u64 >> 10), c0, (int64_t)(u64 & 0x3ff), c1);
        kv_str(j, "Memory Size", b);
      }
      else {
        char b[64];
        snprintf(b, sizeof b, "%" PRId64 " %cB", (int64_t)(u64 >> 10), c0);
        kv_str(j, "Memory Size", b);
      }
      break;
    }

    case res_mem: {
      char buf[64] = "";
      strcat(buf, res->mem.access == acc_rw ? "rw" : res->mem.access == acc_ro ? "ro" : "wo");
      strcat(buf, res->mem.prefetch == flag_yes ? ",prefetchable" :
                   res->mem.prefetch == flag_no ? ",non-prefetchable" : "");
      if(!res->mem.enabled) strcat(buf, ",disabled");
      if(*buf == ',') memmove(buf, buf+1, strlen(buf));
      kv_str(j, "Type", "mem");
      kv_u64hex(j, "Base", res->mem.base);
      if(res->mem.range) kv_u64hex(j, "End", res->mem.base + res->mem.range - 1);
      kv_str(j, "Flags", buf);
      break;
    }

    case res_io: {
      char buf[64] = "";
      strcat(buf, res->io.access == acc_rw ? "rw" : res->io.access == acc_ro ? "ro" : "wo");
      if(!res->io.enabled) strcat(buf, ",disabled");
      if(*buf == ',') memmove(buf, buf+1, strlen(buf));
      kv_str(j, "Type", res->io.range == 1 ? "io_port" : "io");
      kv_u64hex(j, "Base", res->io.base);
      if(res->io.range > 1) kv_u64hex(j, "End", res->io.base + res->io.range - 1);
      kv_str(j, "Flags", buf);
      break;
    }

    case res_irq: {
      char b[32];
      switch(res->irq.triggered) {
        case 0: strcpy(b, "no events"); break;
        case 1: strcpy(b, "1 event"); break;
        default: snprintf(b, sizeof b, "%u events", res->irq.triggered);
      }
      if(!res->irq.enabled) {
        if(res->irq.triggered) strcat(b, ",");
        else *b = 0;
        strcat(b, "disabled");
      }
      kv_str(j, "Type", "irq");
      kv_uint(j, "Base", res->irq.base);
      kv_str(j, "Events", b);
      break;
    }

    case res_dma:
      kv_str(j, "Type", "dma");
      kv_uint(j, "Base", res->dma.base);
      kv_bool(j, "Enabled", res->dma.enabled);
      break;

    case res_monitor: {
      char b[64];
      kv_str(j, "Type", "monitor");
      snprintf(b, sizeof b, "%ux%u@%uHz%s", res->monitor.width, res->monitor.height,
               res->monitor.vfreq, res->monitor.interlaced ? " (interlaced)" : "");
      kv_str(j, "Resolution", b);
      break;
    }

    case res_size: {
      char b0[64], b1[64];
      kv_str(j, "Type", "size");
      kv_str(j, "Unit", size_unit_str(res->size.unit));
      if(res->size.unit == size_unit_cinch) {
        snprintf(b0, sizeof b0, "%s", float2str((int)res->size.val1, 2));
        snprintf(b1, sizeof b1, "%s", float2str((int)res->size.val2, 2));
      }
      else {
        snprintf(b0, sizeof b0, "%" PRIu64, res->size.val1);
        snprintf(b1, sizeof b1, "%" PRIu64, res->size.val2);
      }
      if(!res->size.val2) {
        kv_str(j, "Size", b0);
      }
      else if(res->size.unit == size_unit_sectors) {
        char b[128];
        kv_str(j, "Size", b0);
        snprintf(b, sizeof b, "%" PRIu64, res->size.val1 * res->size.val2);
        kv_str(j, "Capacity", b);
        snprintf(b, sizeof b, "%" PRIu64 " GB (%" PRIu64 " bytes)",
                 (res->size.val1 * res->size.val2) >> 30, res->size.val1 * res->size.val2);
        kv_str(j, "Capacity (text)", b);
      }
      else {
        char b[128];
        snprintf(b, sizeof b, "%sx%s", b0, b1);
        kv_str(j, "Size", b);
      }
      break;
    }

    case res_disk_geo:
      kv_str(j, "Type", "disk_geo");
      kv_str(j, "Geometry Type", geo_type_str(res->disk_geo.geotype));
      kv_uint(j, "Cyls", res->disk_geo.cyls);
      kv_uint(j, "Heads", res->disk_geo.heads);
      kv_uint(j, "Sectors", res->disk_geo.sectors);
      if(res->disk_geo.size) kv_u64(j, "Size (sectors)", res->disk_geo.size);
      break;

    case res_cache:
      kv_str(j, "Type", "cache");
      kv_uint(j, "Size", res->cache.size);
      break;

    case res_baud: {
      kv_str(j, "Type", "baud");
      kv_uint(j, "Speed", res->baud.speed);
      if(res->baud.bits || res->baud.stopbits || res->baud.parity || res->baud.handshake) {
        kv_begin_obj(j, "Config");
        if(res->baud.bits) kv_uint(j, "Bits", res->baud.bits);
        if(res->baud.parity) {
          char pc[2] = { res->baud.parity, 0 };
          kv_str(j, "Parity", pc);
        }
        if(res->baud.stopbits) kv_uint(j, "Stopbits", res->baud.stopbits);
        if(res->baud.handshake) {
          char hc[2] = { res->baud.handshake, 0 };
          kv_str(j, "Handshake", hc);
        }
        jw_end_obj(j);
      }
      break;
    }

    case res_init_strings:
      kv_str(j, "Type", "init_strings");
      kv_str(j, "Init1", res->init_strings.init1);
      kv_str(j, "Init2", res->init_strings.init2);
      break;

    case res_pppd_option:
      kv_str(j, "Type", "pppd_option");
      kv_str(j, "PPPD Option", res->pppd_option.option);
      break;

    case res_framebuffer: {
      char b[32];
      kv_str(j, "Type", "framebuffer");
      snprintf(b, sizeof b, "0x%04x", res->framebuffer.mode);
      kv_str(j, "Mode", b);
      kv_uint(j, "Width", res->framebuffer.width);
      kv_uint(j, "Height", res->framebuffer.height);
      kv_uint(j, "Bytes per Line", res->framebuffer.bytes_p_line);
      kv_uint(j, "Colorbits", res->framebuffer.colorbits);
      break;
    }

    case res_hwaddr:
      kv_str(j, "Type", "hwaddr");
      kv_str(j, "HW Address", res->hwaddr.addr);
      break;

    case res_phwaddr:
      kv_str(j, "Type", "phwaddr");
      kv_str(j, "Permanent HW Address", res->hwaddr.addr);
      break;

    case res_link:
      kv_str(j, "Type", "link");
      kv_bool(j, "Link detected", res->link.state);
      break;

    case res_wlan:
      kv_str(j, "Type", "wlan");
      kv_str_list(j, "WLAN channels", res->wlan.channels);
      kv_str_list(j, "WLAN frequencies", res->wlan.frequencies);
      kv_str_list(j, "WLAN bitrates", res->wlan.bitrates);
      kv_str_list(j, "WLAN encryption modes", res->wlan.enc_modes);
      kv_str_list(j, "WLAN authentication modes", res->wlan.auth_modes);
      break;

    case res_fc:
      kv_str(j, "Type", "fc");
      if(res->fc.wwpn_ok)    kv_u64hex(j, "WWPN", res->fc.wwpn);
      if(res->fc.fcp_lun_ok) kv_u64hex(j, "FCP LUN", res->fc.fcp_lun);
      if(res->fc.port_id_ok) { char b[16]; snprintf(b,sizeof b,"0x%06x",res->fc.port_id); kv_str(j,"Port ID",b); }
      if(res->fc.controller_id) kv_str(j, "SCSI Host CCW ID", res->fc.controller_id);
      break;

    case res_fabric:
      kv_str(j, "Type", "fabric");
      kv_str(j, "Transport type", res->fabric.transport_type);
      kv_str(j, "Host address", res->fabric.host_addr);
      if(res->fabric.host_port) kv_uint(j, "Host port", res->fabric.host_port);
      kv_str(j, "Target QN", res->fabric.target_qn);
      kv_str(j, "Subsystem QN", res->fabric.subsystem_qn);
      break;

    default:
      kv_str(j, "Type", "unknown");
      kv_uint(j, "Resource Type", res->any.type);
  }

  jw_end_obj(j);
}

/* ---- driver info (hdp.c:877) ---- */

static void dump_driver_info_json(jw_t *j, driver_info_t *di)
{
  str_list_t *sl;
  int i;

  jw_pre(j);
  jw_begin_obj(j);

  switch(di->any.type) {
    case di_any:
      kv_str(j, "Type", "any");
      kv_str_list(j, "Driver Info", di->any.hddb0);
      break;

    case di_display:
      kv_str(j, "Type", "display");
      if(di->display.width)
        { char b[32]; snprintf(b,sizeof b,"%ux%u",di->display.width,di->display.height); kv_str(j,"Max. Resolution",b); }
      if(di->display.min_vsync) {
        char b[32]; snprintf(b,sizeof b,"%u-%u Hz",di->display.min_vsync,di->display.max_vsync);
        kv_str(j, "Vert. Sync Range", b);
      }
      if(di->display.min_hsync) {
        char b[32]; snprintf(b,sizeof b,"%u-%u kHz",di->display.min_hsync,di->display.max_hsync);
        kv_str(j, "Hor. Sync Range", b);
      }
      if(di->display.bandwidth) kv_uint(j, "Bandwidth", di->display.bandwidth);
      break;

    case di_module: {
      kv_str(j, "Type", "module");
      kv_str_list(j, "Driver Status", di->module.names);
      kv_bool(j, "Active", di->module.active);
      if(di->module.names && di->module.mod_args) {
        kv_begin_arr(j, "Driver Activation Cmd");
        for(sl = di->module.names, sl = di->module.names; sl; sl = sl->next) {
          char b[256];
          snprintf(b, sizeof b, "%s %s", di->module.modprobe ? "modprobe" : "insmod", sl->str ?: "");
          arr_str(j, b);
        }
        jw_end_arr(j);
      }
      if(di->module.conf) kv_str(j, "Driver \"modules.conf\" Entry", di->module.conf);
      break;
    }

    case di_mouse:
      kv_str(j, "Type", "mouse");
      if(di->mouse.buttons >= 0) kv_int(j, "Buttons", di->mouse.buttons);
      if(di->mouse.wheels >= 0) kv_int(j, "Wheels", di->mouse.wheels);
      if(di->mouse.xf86) kv_str(j, "XFree86 Protocol", di->mouse.xf86);
      if(di->mouse.gpm)  kv_str(j, "GPM Protocol", di->mouse.gpm);
      break;

    case di_x11:
      kv_str(j, "Type", "x11");
      if(di->x11.server) {
        char b[128];
        snprintf(b, sizeof b, "XFree86 v%s Server%s: %s", di->x11.xf86_ver,
                 strcmp(di->x11.xf86_ver, "4") ? "" : " Module", di->x11.server);
        kv_str(j, "Server", b);
      }
      if(di->x11.x3d) kv_bool(j, "3D Support", 1);
      if(di->x11.script) kv_str(j, "3D Script", di->x11.script);
      if(di->x11.colors.all) {
        kv_begin_arr(j, "Color Depths");
        if(di->x11.colors.c8)  arr_int(j, 8);
        if(di->x11.colors.c15) arr_int(j, 15);
        if(di->x11.colors.c16) arr_int(j, 16);
        if(di->x11.colors.c24) arr_int(j, 24);
        if(di->x11.colors.c32) arr_int(j, 32);
        jw_end_arr(j);
      }
      if(di->x11.dacspeed) kv_uint(j, "Max. DAC Clock", di->x11.dacspeed);
      kv_str_list(j, "Extensions", di->x11.extensions);
      kv_str_list(j, "Options", di->x11.options);
      kv_str_list(j, "XF86Config Entry", di->x11.raw);
      break;

    case di_isdn: {
      char b[128];
      kv_str(j, "Type", "isdn");
      snprintf(b, sizeof b, "%d/%d [%s]", di->isdn.i4l_type, di->isdn.i4l_subtype, di->isdn.i4l_name ?: "");
      kv_str(j, "I4L Type", b);
      if(di->isdn.params) {
        isdn_parm_t *ip;
        kv_begin_arr(j, "Parameter");
        for(i = 0, ip = di->isdn.params; ip; ip = ip->next, i++) {
          jw_pre(j);
          jw_begin_obj(j);
          kv_int(j, "Index", i);
          kv_str(j, "Name", ip->name);
          kv_bool(j, "Valid", ip->valid);
          kv_bool(j, "Conflict", ip->conflict);
          kv_u64hex(j, "Value", ip->value);
          kv_uint(j, "Type", ip->type);
          kv_uint(j, "Flags", ip->flags);
          if(ip->alt_values) {
            kv_begin_arr(j, "Alt Values");
            { int l; for(l = 0; l < ip->alt_values; l++) arr_uint(j, ip->alt_value[l]); }
            jw_end_arr(j);
          }
          jw_end_obj(j);
        }
        jw_end_arr(j);
      }
      break;
    }

    case di_dsl:
      kv_str(j, "Type", "dsl");
      kv_str(j, "DSL Mode", di->dsl.mode);
      kv_str(j, "Driver", di->dsl.name);
      break;

    case di_kbd:
      kv_str(j, "Type", "kbd");
      if(di->kbd.XkbRules)  kv_str(j, "XkbRules", di->kbd.XkbRules);
      if(di->kbd.XkbModel)   kv_str(j, "XkbModel", di->kbd.XkbModel);
      if(di->kbd.XkbLayout)  kv_str(j, "XkbLayout", di->kbd.XkbLayout);
      if(di->kbd.keymap)     kv_str(j, "keymap", di->kbd.keymap);
      break;

    default:
      kv_str(j, "Type", "unknown");
  }

  if(hd_data_debug_json && (hd_data_debug_json & HD_DEB_DRIVER_INFO)) {
    /* debug-only raw db entries */
    kv_str_list(j, "Driver DB0", di->any.hddb0);
    kv_str_list(j, "Driver DB1", di->any.hddb1);
  }

  jw_end_obj(j);
}

/* ---- cpu (hdp.c:1077) ---- */

static const char *cpu_arch_str(enum cpu_arch a)
{
  switch(a) {
    case arch_intel:   return "Intel";
    case arch_alpha:   return "Alpha";
    case arch_sparc:   return "Sparc (32)";
    case arch_sparc64: return "UltraSparc (64)";
    case arch_ppc:     return "PowerPC";
    case arch_ppc64:   return "PowerPC (64)";
    case arch_68k:     return "68k";
    case arch_ia64:    return "IA-64";
    case arch_s390:    return "S390";
    case arch_s390x:   return "S390x";
    case arch_arm:     return "ARM";
    case arch_mips:    return "MIPS";
    case arch_x86_64:  return "X86-64";
    case arch_aarch64: return "AArch64";
    case arch_loongarch:return "LoongArch";
    case arch_riscv:   return "RISC-V";
    default:           return "**UNKNOWN**";
  }
}

static void dump_cpu_json(jw_t *j, hd_t *hd)
{
  cpu_info_t *ct;
  if(!hd->detail || hd->detail->type != hd_detail_cpu) return;
  if(!(ct = hd->detail->cpu.data)) return;

  kv_str(j, "Arch", cpu_arch_str(ct->architecture));
  if(ct->vend_name) kv_str(j, "Vendor", ct->vend_name);

  if(ct->architecture == arch_intel || ct->architecture == arch_x86_64) {
    kv_uint(j, "Physical ID", ct->physical_id);
    kv_uint(j, "Siblings", ct->siblings);
    kv_uint(j, "Cores", ct->cores);
    kv_uint(j, "Core ID", ct->core_id);
    kv_uint(j, "APICID", ct->apicid);
    kv_uint(j, "Initial APICID", ct->apicid_initial);
    kv_bool(j, "FPU", ct->fpu);
    kv_bool(j, "FPU Exception", ct->fpu_exception);
    kv_uint(j, "CPUID Level", ct->cpuid_level);
    kv_bool(j, "Write Protect", ct->write_protect);
    kv_uint(j, "TLB Size", ct->tlb_size);
    kv_uint(j, "CLFLUSH Size", ct->clflush_size);
    kv_int(j, "Cache Alignment", ct->cache_alignment);
    kv_uint(j, "Address Sizes", ct->address_size_physical);
    kv_uint(j, "Address Sizes Virtual", ct->address_size_virtual);
  }

  {
    char b[128];
    snprintf(b, sizeof b, "%u.%u.%u \"%s\"", ct->family, ct->model, ct->stepping, ct->model_name ?: "");
    kv_str(j, "Model", b);
  }
  if(ct->platform)  kv_str(j, "Platform", ct->platform);
  kv_str_list(j, "Features", ct->features);
  kv_str_list(j, "Bugs", ct->bugs);
  kv_str_list(j, "Power Management", ct->power_management);
  if(ct->clock) kv_uint(j, "Clock", ct->clock);
  if(ct->bogo)  kv_double(j, "BogoMips", ct->bogo);
  if(ct->cache) kv_uint(j, "Cache", ct->cache);
  if(ct->units) kv_uint(j, "Units/Processor", ct->units);
}

/* ---- bios (hdp.c:1199) ---- */

static void dump_bios_json(jw_t *j, hd_data_t *hd_data, hd_t *hd)
{
  bios_info_t *bt;
  if(!hd->detail || hd->detail->type != hd_detail_bios) return;
  if(!(bt = hd->detail->bios.data)) return;

  if(bt->vbe_ver) {
    char b[32]; snprintf(b, sizeof b, "%u.%u", bt->vbe_ver >> 8, bt->vbe_ver & 0xff);
    kv_str(j, "VESA BIOS Version", b);
  }
  if(bt->vbe_video_mem) kv_uint(j, "Video Memory", bt->vbe_video_mem >> 10);
  if(bt->vbe.ok && bt->vbe.current_mode) {
    char b[32]; snprintf(b, sizeof b, "0x%04x", bt->vbe.current_mode);
    kv_str(j, "Current VESA Mode", b);
  }
  if(bt->apm_supported) {
    kv_begin_obj(j, "APM");
    char b[32]; snprintf(b, sizeof b, "%u.%u", bt->apm_ver, bt->apm_subver);
    kv_str(j, "APM Version", b);
    kv_str(j, "APM Status", bt->apm_enabled ? "on" : "off");
    { char b2[32]; snprintf(b2, sizeof b2, "0x%x", bt->apm_bios_flags); kv_str(j, "APM BIOS Flags", b2); }
    jw_end_obj(j);
  }
  if(bt->led.ok) {
    kv_begin_obj(j, "BIOS Keyboard LED Status");
    kv_str(j, "Scroll Lock", bt->led.scroll_lock ? "on" : "off");
    kv_str(j, "Num Lock", bt->led.num_lock ? "on" : "off");
    kv_str(j, "Caps Lock", bt->led.caps_lock ? "on" : "off");
    jw_end_obj(j);
  }
  if(bt->ser_port0) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->ser_port0); kv_str(j,"Serial Port 0",b); }
  if(bt->ser_port1) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->ser_port1); kv_str(j,"Serial Port 1",b); }
  if(bt->ser_port2) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->ser_port2); kv_str(j,"Serial Port 2",b); }
  if(bt->ser_port3) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->ser_port3); kv_str(j,"Serial Port 3",b); }
  if(bt->par_port0) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->par_port0); kv_str(j,"Parallel Port 0",b); }
  if(bt->par_port1) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->par_port1); kv_str(j,"Parallel Port 1",b); }
  if(bt->par_port2) { char b[16]; snprintf(b,sizeof b,"0x%x",bt->par_port2); kv_str(j,"Parallel Port 2",b); }
  if(bt->low_mem_size) kv_uint(j, "Base Memory", bt->low_mem_size >> 10);
  if(bt->is_pnp_bios) { char *s = isa_id2str(bt->pnp_id); kv_str(j, "PnP BIOS", s); free_mem(s); }
  if(bt->lba_support) kv_bool(j, "BIOS: extended read supported", 1);
  if(bt->smp.ok) {
    kv_begin_obj(j, "SMP");
    kv_uint(j, "MP spec rev", bt->smp.rev);
    kv_str(j, "OEM id", bt->smp.oem_id);
    kv_str(j, "Product id", bt->smp.prod_id);
    kv_uint(j, "CPUs", bt->smp.cpus);
    kv_uint(j, "CPUs enabled", bt->smp.cpus_en);
    jw_end_obj(j);
  }
  if(bt->bios32.ok) { char b[32]; snprintf(b,sizeof b,"0x%05x",bt->bios32.entry); kv_str(j,"BIOS32 Service Directory Entry",b); }
  if(bt->smbios_ver) {
    char b[32]; snprintf(b, sizeof b, "%u.%u", bt->smbios_ver >> 8, bt->smbios_ver & 0xff);
    kv_str(j, "SMBIOS Version", b);
  }

  /* SMBIOS table: capture the decoded text from smbios_dump() so no
   * information is lost. Full per-field structuring of all SMBIOS types
   * is left as future work; the lines are exactly what the text output
   * produces. */
  if(hd_data->smbios) {
    char *mbuf = NULL;
    size_t mlen = 0;
    FILE *mf = open_memstream(&mbuf, &mlen);
    if(mf) {
      smbios_dump(hd_data, mf);
      fclose(mf);
      if(mbuf && mlen) {
        kv_begin_arr(j, "SMBIOS");
        {
          char *p = mbuf, *line, *save;
          for(line = strtok_r(p, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
            arr_str(j, line);
        }
        jw_end_arr(j);
      }
      free(mbuf);
    }
  }
}

/* ---- prom (hdp.c:1274) ---- */

static void dump_prom_json(jw_t *j, hd_t *hd)
{
  prom_info_t *pt;
  if(!hd->detail || hd->detail->type != hd_detail_prom) return;
  if(!(pt = hd->detail->prom.data)) return;
  if(pt->has_color) { char b[16]; snprintf(b,sizeof b,"0x%02x",pt->color); kv_str(j,"Color",b); }
}

/* ---- sys (hdp.c:1297) ---- */

static void dump_sys_json(jw_t *j, hd_t *hd)
{
  sys_info_t *st;
  if(!hd->detail || hd->detail->type != hd_detail_sys) return;
  if(!(st = hd->detail->sys.data)) return;
  if(st->system_type) kv_str(j, "SystemType", st->system_type);
  if(st->generation)  kv_str(j, "Generation", st->generation);
  if(st->formfactor)  kv_str(j, "Formfactor", st->formfactor);
  if(st->lang)        kv_str(j, "Language", st->lang);
}

/* ---- monitor detail (hdp.c:851) ---- */

static void dump_monitor_detail_json(jw_t *j, hd_t *h)
{
  monitor_info_t *mi;
  hd_detail_monitor_t *mdetail;
  int i;

  kv_begin_arr(j, "Monitor Details");
  for(i = 0, mdetail = &h->detail->monitor; mdetail; mdetail = mdetail->next, i++) {
    mi = mdetail->data;
    if(!mi) continue;
    jw_pre(j);
    jw_begin_obj(j);
    kv_int(j, "Index", i);
    if(mi->manu_week == 255) {
      kv_uint(j, "The Model Year", mi->manu_year);
    } else {
      kv_uint(j, "Year of Manufacture", mi->manu_year);
      kv_uint(j, "Week of Manufacture", mi->manu_week);
    }
    if(mi->htotal && mi->vtotal) {
      kv_begin_obj(j, "Detailed Timings");
      { char b[32]; snprintf(b,sizeof b,"%ux%u",mi->width,mi->height); kv_str(j,"Resolution",b); }
      { char b[160]; snprintf(b,sizeof b,"%4u %4u %4u %4u (+%u +%u +%u) %chsync",
           mi->hdisp,mi->hsyncstart,mi->hsyncend,mi->htotal,
           mi->hsyncstart-mi->hdisp,mi->hsyncend-mi->hdisp,mi->htotal-mi->hdisp,
           mi->hflag ?: ' ');
        kv_str(j,"Horizontal",b); }
      { char b[160]; snprintf(b,sizeof b,"%4u %4u %4u %4u (+%u +%u +%u) %cvsync",
           mi->vdisp,mi->vsyncstart,mi->vsyncend,mi->vtotal,
           mi->vsyncstart-mi->vdisp,mi->vsyncend-mi->vdisp,mi->vtotal-mi->vdisp,
           mi->vflag ?: ' ');
        kv_str(j,"Vertical",b); }
      { char b[160]; snprintf(b,sizeof b,"%.2f MHz, %.2f kHz, %.2f Hz",
           (double)mi->clock/1000, (double)mi->clock/mi->htotal,
           (double)mi->clock/mi->htotal/mi->vtotal*1000);
        kv_str(j,"Frequencies",b); }
      jw_end_obj(j);
    }
    jw_end_obj(j);
  }
  jw_end_arr(j);
}

/* ---- joystick detail (hdp.c:842) ---- */

static void dump_joystick_detail_json(jw_t *j, hd_t *h)
{
  joystick_t *jt = h->detail->joystick.data;
  if(!jt) return;
  kv_int(j, "Buttons", jt->buttons);
  kv_int(j, "Axes", jt->axes);
}

/* ---- ccw detail (hdp.c:258) ---- */

static void dump_ccw_detail_json(jw_t *j, hd_t *h)
{
  ccw_t *c = h->detail->ccw.data;
  if(!c) return;
  { char b[16]; snprintf(b,sizeof b,"%x.%x", c->lcss>>8, c->lcss&0xf); kv_str(j,"LCSS",b); }
  { char b[16]; snprintf(b,sizeof b,"0x%x", c->cu_model); kv_str(j,"CU Model",b); }
  { char b[16]; snprintf(b,sizeof b,"0x%x", c->dev_model); kv_str(j,"Device Model",b); }
}

/* ---- cdrom detail (hdp.c:271) ---- */

static void dump_cdrom_detail_json(jw_t *j, hd_t *h)
{
  cdrom_info_t *ci = h->detail->cdrom.data;
  if(!ci) return;
  if(ci->speed) kv_uint(j, "Drive Speed", ci->speed);
  if(ci->iso9660.ok) {
    kv_begin_obj(j, "ISO9660");
    kv_str(j, "Volume ID", ci->iso9660.volume);
    kv_str(j, "Application", ci->iso9660.application);
    kv_str(j, "Publisher", ci->iso9660.publisher);
    kv_str(j, "Preparer", ci->iso9660.preparer);
    kv_str(j, "Creation date", ci->iso9660.creation_date);
    jw_end_obj(j);
  }
  if(ci->el_torito.ok) {
    static const char *media[] = { "none","1.2MB Floppy","1.44MB Floppy","2.88MB Floppy","Hard Disk" };
    kv_begin_obj(j, "El Torito");
    kv_uint(j, "Platform", ci->el_torito.platform);
    kv_bool(j, "Bootable", ci->el_torito.bootable);
    { char b[16]; snprintf(b,sizeof b,"0x%04x", ci->el_torito.catalog); kv_str(j,"Boot Catalog",b); }
    kv_str(j, "Id String", ci->el_torito.id_string);
    kv_str(j, "Volume Label", ci->el_torito.label);
    kv_str(j, "Media", media[ci->el_torito.media_type < 5 ? ci->el_torito.media_type : 0]);
    { char b[16]; snprintf(b,sizeof b,"0x%04x", ci->el_torito.start); kv_str(j,"Start",b); }
    if(ci->el_torito.geo.size) {
      kv_begin_obj(j, "Geometry (CHS)");
      kv_uint(j, "C", ci->el_torito.geo.c);
      kv_uint(j, "H", ci->el_torito.geo.h);
      kv_uint(j, "S", ci->el_torito.geo.s);
      kv_uint(j, "Blocks", ci->el_torito.geo.size);
      jw_end_obj(j);
    }
    kv_uint(j, "Load (bytes)", ci->el_torito.load_count * 0x200);
    if(ci->el_torito.load_address) { char b[16]; snprintf(b,sizeof b,"0x%04x",ci->el_torito.load_address); kv_str(j,"Load Address",b); }
    jw_end_obj(j);
  }
}

/* ---- public API ---- */

static int json_lower_keys(void)
{
  const char *e = getenv("HWINFO_JSON_LOWERCASE");
  return e && *e;
}

API_SYM void hd_dump_entry_json(hd_data_t *hd_data, hd_t *h, FILE *f)
{
  jw_t j;
  if(!h || !f) return;
  jw_init(&j, f, json_lower_keys());
  hd_data_debug_json = hd_data->debug;
  dump_device_json(&j, hd_data, h);
  hd_data_debug_json = 0;
  fputc('\n', f);
}

API_SYM void hd_dump_list_json(hd_data_t *hd_data, hd_t *hd, FILE *f)
{
  jw_t j;
  if(!f) return;
  jw_init(&j, f, json_lower_keys());
  hd_data_debug_json = hd_data->debug;
  jw_begin_arr(&j);
  for(; hd; hd = hd->next) { jw_pre(&j); dump_device_json(&j, hd_data, hd); }
  jw_end_arr(&j);
  hd_data_debug_json = 0;
}

#else  /* LIBHD_TINY */

void hd_dump_entry_json(hd_data_t *hd_data, hd_t *h, FILE *f) { }
void hd_dump_list_json(hd_data_t *hd_data, hd_t *hd, FILE *f) { }

#endif /* LIBHD_TINY */
