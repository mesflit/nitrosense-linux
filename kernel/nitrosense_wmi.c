// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Acer NitroSense WMI/EC Linux Driver (ported from NitroSense 5.2.84)
 *
 * Clean-room Linux kernel module implementing the Acer Gaming WMI
 * (AcerGamingFunction, APGeAction, APGeEvent) interfaces observed via
 * static analysis of Acer NitroSense 5.2.84 (AcerHardwareService.exe,
 * AcerAgentService.exe, AcerECKeyboardController.dll, AcerQAAgent.exe)
 * with first-class support for Acer Nitro ANV15-41 and compatible
 * Nitro/Predator laptops.
 *
 * Compatible with Linux 6.14+ / 7.3+ (CachyOS Clang/LLVM & GCC).
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/acpi.h>
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/hwmon.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/input/sparse-keymap.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/platform_profile.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/types.h>
#include <linux/version.h>
#include <linux/wmi.h>

#define DRIVER_NAME "nitrosense"
#define DRIVER_VERSION "5.2.84-1"

/*
 * Acer WMI GUIDs (verified on Acer Nitro ANV15-41 BIOS V1.51 & NitroSense 5.2.84)
 */
#define NITRO_WMI_GAMING_GUID		"7A4DDFE7-5B5D-40B4-8595-4408E0CC7F56" /* AcerGamingFunction (WMID_GUID4) */
#define NITRO_WMI_APGE_ACTION_GUID	"61EF69EA-865C-4BC3-A502-A0DEBA0CB531" /* APGeAction (WMID_GUID3) */
#define NITRO_WMI_BATTERY_GUID		"79772EC5-04B1-4BFD-843C-61E7F77B6CC9" /* Battery Health (WMID_GUID5) */
#define NITRO_WMI_EVENT_GUID		"676AA15E-6A47-4D9F-A2CC-1E6D18D14026" /* APGeEvent */

/*
 * AcerGamingFunction (WMID_GUID4) Method IDs
 */
#define ACER_GAMING_SET_PROFILE_MID		1
#define ACER_GAMING_SET_LED_MID			2
#define ACER_GAMING_GET_PROFILE_MID		3
#define ACER_GAMING_GET_LED_MID			4
#define ACER_GAMING_GET_SYS_INFO_MID		5
#define ACER_GAMING_SET_RGB_KB_MID		6
#define ACER_GAMING_GET_RGB_KB_MID		7
#define ACER_GAMING_SET_FAN_BEHAVIOR_MID	14
#define ACER_GAMING_GET_FAN_BEHAVIOR_MID	15
#define ACER_GAMING_SET_FAN_SPEED_MID		16
#define ACER_GAMING_GET_FAN_SPEED_MID		17
#define ACER_GAMING_SET_FAN_TABLE_MID		18
#define ACER_GAMING_GET_FAN_TABLE_MID		19
#define ACER_GAMING_SET_KB_BACKLIGHT_MID	20
#define ACER_GAMING_GET_KB_BACKLIGHT_MID	21
#define ACER_GAMING_SET_MISC_SETTING_MID	22
#define ACER_GAMING_GET_MISC_SETTING_MID	23

/*
 * APGeAction (WMID_GUID5) Method IDs
 */
#define ACER_APGE_SET_FUNCTION_MID		1
#define ACER_APGE_GET_FUNCTION_MID		2
#define ACER_APGE_GET_BATTERY_HEALTH_MID	20
#define ACER_APGE_SET_BATTERY_HEALTH_MID	21

/*
 * GetGamingMiscSetting / SetGamingMiscSetting indices
 * (verified from AcerHardwareService.exe & AcerAgentService.exe)
 */
#define MISC_SETTING_GPU_MODE			0x02
#define MISC_SETTING_OC_1			0x05
#define MISC_SETTING_BOOT_ANIM_SOUND		0x06
#define MISC_SETTING_OC_2			0x07
#define MISC_SETTING_DGPU_SUPPORT		0x09
#define MISC_SETTING_SUPPORTED_PROFILES		0x0A
#define MISC_SETTING_OPERATION_MODE		0x0B

/*
 * Operation / Thermal Profile values (MiscSetting 0x0A bitmask & 0x0B value)
 */
enum nitro_op_mode {
	NITRO_MODE_QUIET	= 0x00,
	NITRO_MODE_BALANCED	= 0x01,
	NITRO_MODE_PERFORMANCE	= 0x04,
	NITRO_MODE_TURBO	= 0x05,
	NITRO_MODE_ECO		= 0x06,
};

/*
 * GetGamingSysInfo commands & sensor IDs
 * (verified from AcerAgentService.exe 0x14003c9e4..0x14003d078)
 */
#define SYSINFO_CMD_SUPPORTED_SENSORS		0x0000
#define SYSINFO_CMD_SENSOR_READING		0x0001
#define SYSINFO_CMD_BATTERY_BOOST		0x0002

#define SENSOR_CPU_TEMP				0x01
#define SENSOR_CPU_FAN_RPM			0x02
#define SENSOR_SYS_TEMP				0x03
#define SENSOR_GPU1_FAN_RPM			0x06
#define SENSOR_SYS1_FAN_RPM			0x08
#define SENSOR_GPU2_FAN_RPM			0x09
#define SENSOR_GPU1_TEMP			0x0A

#define SYSINFO_STATUS_MASK			GENMASK_ULL(7, 0)
#define SYSINFO_SENSOR_INDEX_MASK		GENMASK_ULL(15, 8)
#define SYSINFO_SENSOR_VALUE_MASK		GENMASK_ULL(23, 8)
#define SYSINFO_SUPPORTED_SENSORS_MASK		GENMASK_ULL(39, 24)

/*
 * Fan behavior constants (SetGamingFanBehavior / SetGamingFanSpeed)
 * Fan mask bits: bit 0 = CPU (0x01), bit 3 = GPU (0x08), both = 0x09
 * Mode bits (2 bits per fan, shifted << 16): 01=Auto, 10=Max/Turbo, 11=Custom
 */
#define FAN_BEHAVIOR_AUTO_ALL			0x00410009ULL
#define FAN_BEHAVIOR_MAX_ALL			0x00820009ULL
#define FAN_BEHAVIOR_CUSTOM_ALL			0x00C30009ULL
#define FAN_BEHAVIOR_CPU_AUTO			0x00010001ULL
#define FAN_BEHAVIOR_CPU_CUSTOM			0x00030001ULL
#define FAN_BEHAVIOR_GPU_AUTO			0x00400008ULL
#define FAN_BEHAVIOR_GPU_CUSTOM			0x00C00008ULL

#define FAN_INDEX_CPU				1
#define FAN_INDEX_GPU				4

/*
 * Battery Health Control (APGeAction Methods 20 & 21)
 */
#define BATTERY_FUNC_HEALTH_LIMITER		1
#define BATTERY_FUNC_CALIBRATION		2

struct battery_health_get_in {
	u8 battery_no;
	u8 function_query;
	u8 reserved[2];
} __packed;

struct battery_health_get_out {
	u8 function_list;
	u8 ret[2];
	u8 function_status[5];
} __packed;

struct battery_health_set_in {
	u8 battery_no;
	u8 function_mask;
	u8 function_status;
	u8 reserved[5];
} __packed;

struct battery_health_set_out {
	u8 ret;
	u8 reserved;
} __packed;

/*
 * APGeEvent payload (WMID_EVENT_GUID)
 */
enum nitro_wmi_event_id {
	NITRO_EVT_HOTKEY		= 0x01,
	NITRO_EVT_TURBO_MODE_KEY	= 0x07,
	NITRO_EVT_AC_STATUS		= 0x08,
	NITRO_EVT_BATTERY_BOOST		= 0x09,
	NITRO_EVT_CALIBRATION		= 0x0B,
};

struct nitro_wmi_event {
	u8 function;
	u8 key_num;
	u16 device_state;
	u16 reserved1;
	u8 kbd_dock_state;
	u8 reserved2;
} __packed;

static const struct key_entry nitro_keymap[] = {
	{ KE_KEY, 0x01, { KEY_WLAN } },
	{ KE_KEY, 0x12, { KEY_BLUETOOTH } },
	{ KE_KEY, 0x23, { KEY_PROG3 } },		/* NitroSense / PredatorSense key */
	{ KE_KEY, 0x29, { KEY_PROG3 } },
	{ KE_KEY, 0x64, { KEY_SWITCHVIDEOMODE } },
	{ KE_KEY, 0x82, { KEY_TOUCHPAD_TOGGLE } },
	{ KE_IGNORE, 0x84, { KEY_KBDILLUMTOGGLE } },
	{ KE_KEY, 0x85, { KEY_TOUCHPAD_TOGGLE } },
	{ KE_END, 0 }
};

/* Module parameters */
static bool cycle_profile_on_key = true;
module_param(cycle_profile_on_key, bool, 0644);
MODULE_PARM_DESC(cycle_profile_on_key,
		 "Cycle thermal profiles on Nitro/Mode hotkey press (default: true)");

static bool enforce_ac_for_perf = true;
module_param(enforce_ac_for_perf, bool, 0644);
MODULE_PARM_DESC(enforce_ac_for_perf,
		 "Match NitroSense AC power check before enabling Performance/Turbo/Quiet modes (default: true)");

static bool allow_coexist = true;
module_param(allow_coexist, bool, 0444);
MODULE_PARM_DESC(allow_coexist,
		 "Continue loading if another driver already owns WMI event notifications (default: true)");

struct nitrosense_priv {
	struct platform_device *pdev;
	struct device *hwmon_dev;
	struct device *pp_dev;
	struct input_dev *input_dev;
	struct mutex lock;

	u64 supported_sensors;
	u8 supported_profiles;
	u8 max_perf_mode;
	u8 last_non_turbo_mode;
	u8 dgpu_mux_supported;

	int cached_cpu_fan_pct;
	int cached_gpu_fan_pct;
	int cached_fan_mode; /* 0=auto, 1=max, 2=custom */

	u32 last_event_code;
	bool wmi_event_registered;
};

static struct nitrosense_priv *g_nitro;

/* --------------------------------------------------------------------------
 * Low-level WMI helpers
 * -------------------------------------------------------------------------- */

static int nitro_wmi_call_u64(const char *guid, u32 method_id,
			      u64 in_val, u64 *out_val)
{
	struct acpi_buffer input = { sizeof(in_val), &in_val };
	struct acpi_buffer output = { ACPI_ALLOCATE_BUFFER, NULL };
	union acpi_object *obj;
	acpi_status status;
	u64 res = 0;

	status = wmi_evaluate_method(guid, 0, method_id, &input, &output);
	if (ACPI_FAILURE(status))
		return -EIO;

	obj = output.pointer;
	if (!obj)
		return out_val ? -ENODATA : 0;

	if (obj->type == ACPI_TYPE_INTEGER) {
		res = obj->integer.value;
	} else if (obj->type == ACPI_TYPE_BUFFER) {
		if (obj->buffer.length >= sizeof(u64))
			memcpy(&res, obj->buffer.pointer, sizeof(u64));
		else if (obj->buffer.length >= sizeof(u32)) {
			u32 tmp = 0;
			memcpy(&tmp, obj->buffer.pointer, sizeof(u32));
			res = tmp;
		} else if (obj->buffer.length > 0) {
			memcpy(&res, obj->buffer.pointer, obj->buffer.length);
		}
	} else {
		kfree(obj);
		return -EPROTO;
	}

	kfree(obj);
	if (out_val)
		*out_val = res;
	return 0;
}

static int nitro_wmi_call_u32(const char *guid, u32 method_id,
			      u32 in_val, u64 *out_val)
{
	struct acpi_buffer input = { sizeof(in_val), &in_val };
	struct acpi_buffer output = { ACPI_ALLOCATE_BUFFER, NULL };
	union acpi_object *obj;
	acpi_status status;
	u64 res = 0;

	status = wmi_evaluate_method(guid, 0, method_id, &input, &output);
	if (ACPI_FAILURE(status))
		return -EIO;

	obj = output.pointer;
	if (!obj)
		return out_val ? -ENODATA : 0;

	if (obj->type == ACPI_TYPE_INTEGER) {
		res = obj->integer.value;
	} else if (obj->type == ACPI_TYPE_BUFFER) {
		if (obj->buffer.length >= sizeof(u64))
			memcpy(&res, obj->buffer.pointer, sizeof(u64));
		else if (obj->buffer.length >= sizeof(u32)) {
			u32 tmp = 0;
			memcpy(&tmp, obj->buffer.pointer, sizeof(u32));
			res = tmp;
		} else if (obj->buffer.length > 0) {
			memcpy(&res, obj->buffer.pointer, obj->buffer.length);
		}
	} else {
		kfree(obj);
		return -EPROTO;
	}

	kfree(obj);
	if (out_val)
		*out_val = res;
	return 0;
}

static int nitro_wmi_call_buf(const char *guid, u32 method_id,
			      const void *in_buf, size_t in_len,
			      void *out_buf, size_t *out_len)
{
	struct acpi_buffer input = { in_len, (void *)in_buf };
	struct acpi_buffer output = { ACPI_ALLOCATE_BUFFER, NULL };
	union acpi_object *obj;
	acpi_status status;

	status = wmi_evaluate_method(guid, 0, method_id, &input, &output);
	if (ACPI_FAILURE(status))
		return -EIO;

	obj = output.pointer;
	if (!obj)
		return out_buf ? -ENODATA : 0;

	if (out_buf && out_len) {
		if (obj->type == ACPI_TYPE_BUFFER) {
			size_t n = min_t(size_t, *out_len, obj->buffer.length);
			memcpy(out_buf, obj->buffer.pointer, n);
			*out_len = n;
		} else if (obj->type == ACPI_TYPE_INTEGER) {
			size_t n = min_t(size_t, *out_len, sizeof(u64));
			memcpy(out_buf, &obj->integer.value, n);
			*out_len = n;
		} else {
			kfree(obj);
			return -EPROTO;
		}
	}

	kfree(obj);
	return 0;
}

/* Convenience wrappers */
static int gaming_get_misc(u8 index, u8 *val)
{
	u64 res = 0;
	int ret;

	ret = nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_GET_MISC_SETTING_MID,
				 index, &res);
	if (ret)
		return ret;

	if ((res & 0xFF) != 0)
		return -EIO;

	*val = (res >> 8) & 0xFF;
	return 0;
}

static int gaming_set_misc(u8 index, u8 val)
{
	u64 in = ((u64)val << 8) | index;
	u64 res = 0;
	int ret;

	ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_SET_MISC_SETTING_MID,
				 in, &res);
	if (ret)
		return ret;

	if ((res & 0xFF) != 0)
		return -EIO;

	return 0;
}

static int gaming_get_sys_info(u32 cmd, u64 *out)
{
	u64 res = 0;
	int ret;

	ret = nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_GET_SYS_INFO_MID,
				 cmd, &res);
	if (ret)
		return ret;

	if (FIELD_GET(SYSINFO_STATUS_MASK, res) != 0)
		return -EIO;

	*out = res;
	return 0;
}

static int nitro_is_ac_online(void)
{
	int supplied = power_supply_is_system_supplied();
	u64 res = 0;
	int ret;

	/* Prefer Linux power_supply class (reliable on Nitro ANV15-41) */
	if (supplied > 0)
		return 1;
	if (supplied == 0)
		return 0;

	/* Fallback to APGeAction (WMID_GUID3)::GetFunction(0x0A) */
	if (wmi_has_guid(NITRO_WMI_APGE_ACTION_GUID)) {
		ret = nitro_wmi_call_u64(NITRO_WMI_APGE_ACTION_GUID,
					 ACER_APGE_GET_FUNCTION_MID,
					 0x0A, &res);
		if (!ret && (res & 0xFF) == 0)
			return !!((res >> 8) & 0x03);
	}

	return 1;
}

/* --------------------------------------------------------------------------
 * Fan Control (Methods 14..17)
 * -------------------------------------------------------------------------- */

static inline u64 nitro_fan_speed_arg(int pct, int fan_index)
{
	return (((u64)(pct & 0xFF) << 8) | (u64)(fan_index & 0xFF));
}

static int nitro_set_fan_speed_locked(struct nitrosense_priv *priv,
				      int cpu_pct, int gpu_pct)
{
	int ret;

	if (cpu_pct < 0 || cpu_pct > 100 || gpu_pct < 0 || gpu_pct > 100)
		return -EINVAL;

	if (cpu_pct == 0 && gpu_pct == 0) {
		ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
					 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
					 FAN_BEHAVIOR_AUTO_ALL, NULL);
		if (ret)
			return ret;
		priv->cached_fan_mode = 0;
	} else if (cpu_pct == 100 && gpu_pct == 100) {
		ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
					 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
					 FAN_BEHAVIOR_MAX_ALL, NULL);
		if (ret)
			return ret;
		priv->cached_fan_mode = 1;
	} else {
		if (cpu_pct == 0) {
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
						 FAN_BEHAVIOR_CPU_AUTO, NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
						 FAN_BEHAVIOR_GPU_CUSTOM, NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_SPEED_MID,
						 nitro_fan_speed_arg(gpu_pct, FAN_INDEX_GPU),
						 NULL);
			if (ret)
				return ret;
		} else if (gpu_pct == 0) {
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
						 FAN_BEHAVIOR_GPU_AUTO, NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
						 FAN_BEHAVIOR_CPU_CUSTOM, NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_SPEED_MID,
						 nitro_fan_speed_arg(cpu_pct, FAN_INDEX_CPU),
						 NULL);
			if (ret)
				return ret;
		} else {
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_BEHAVIOR_MID,
						 FAN_BEHAVIOR_CUSTOM_ALL, NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_SPEED_MID,
						 nitro_fan_speed_arg(cpu_pct, FAN_INDEX_CPU),
						 NULL);
			if (ret)
				return ret;
			ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
						 ACER_GAMING_SET_FAN_SPEED_MID,
						 nitro_fan_speed_arg(gpu_pct, FAN_INDEX_GPU),
						 NULL);
			if (ret)
				return ret;
		}
		priv->cached_fan_mode = 2;
	}

	priv->cached_cpu_fan_pct = cpu_pct;
	priv->cached_gpu_fan_pct = gpu_pct;
	return 0;
}

/* --------------------------------------------------------------------------
 * Platform Profile subsystem (Linux 6.14+ / 7.3 API)
 * -------------------------------------------------------------------------- */

static int nitro_op_mode_to_pp(u8 mode, enum platform_profile_option *out)
{
	switch (mode) {
	case NITRO_MODE_ECO:
		*out = PLATFORM_PROFILE_LOW_POWER;
		return 0;
	case NITRO_MODE_QUIET:
		*out = PLATFORM_PROFILE_QUIET;
		return 0;
	case NITRO_MODE_BALANCED:
		*out = PLATFORM_PROFILE_BALANCED;
		return 0;
	case NITRO_MODE_PERFORMANCE:
		*out = PLATFORM_PROFILE_BALANCED_PERFORMANCE;
		return 0;
	case NITRO_MODE_TURBO:
		*out = PLATFORM_PROFILE_PERFORMANCE;
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static int nitro_pp_to_op_mode(enum platform_profile_option profile, u8 *out)
{
	switch (profile) {
	case PLATFORM_PROFILE_LOW_POWER:
		*out = NITRO_MODE_ECO;
		return 0;
	case PLATFORM_PROFILE_QUIET:
		*out = NITRO_MODE_QUIET;
		return 0;
	case PLATFORM_PROFILE_BALANCED:
		*out = NITRO_MODE_BALANCED;
		return 0;
	case PLATFORM_PROFILE_BALANCED_PERFORMANCE:
		*out = NITRO_MODE_PERFORMANCE;
		return 0;
	case PLATFORM_PROFILE_PERFORMANCE:
		*out = NITRO_MODE_TURBO;
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static int nitro_pp_probe(void *drvdata, unsigned long *choices)
{
	struct nitrosense_priv *priv = drvdata;
	u8 mask = 0;
	int ret;

	ret = gaming_get_misc(MISC_SETTING_SUPPORTED_PROFILES, &mask);
	if (ret)
		return ret;

	priv->supported_profiles = mask;
	priv->max_perf_mode = NITRO_MODE_BALANCED;
	priv->last_non_turbo_mode = NITRO_MODE_BALANCED;

	if (mask & BIT(NITRO_MODE_ECO)) {
		set_bit(PLATFORM_PROFILE_LOW_POWER, choices);
		priv->max_perf_mode = NITRO_MODE_ECO;
	}
	if (mask & BIT(NITRO_MODE_QUIET)) {
		set_bit(PLATFORM_PROFILE_QUIET, choices);
		priv->max_perf_mode = NITRO_MODE_QUIET;
	}
	if (mask & BIT(NITRO_MODE_BALANCED)) {
		set_bit(PLATFORM_PROFILE_BALANCED, choices);
		priv->max_perf_mode = NITRO_MODE_BALANCED;
	}
	if (mask & BIT(NITRO_MODE_PERFORMANCE)) {
		set_bit(PLATFORM_PROFILE_BALANCED_PERFORMANCE, choices);
		priv->max_perf_mode = NITRO_MODE_PERFORMANCE;
	}
	if (mask & BIT(NITRO_MODE_TURBO)) {
		set_bit(PLATFORM_PROFILE_PERFORMANCE, choices);
		priv->max_perf_mode = NITRO_MODE_TURBO;
	}

	return 0;
}

static int nitro_pp_get(struct device *dev, enum platform_profile_option *profile)
{
	u8 mode = 0;
	int ret;

	ret = gaming_get_misc(MISC_SETTING_OPERATION_MODE, &mode);
	if (ret)
		return ret;

	return nitro_op_mode_to_pp(mode, profile);
}

static int nitro_set_op_mode_locked(struct nitrosense_priv *priv, u8 mode)
{
	int on_ac;
	int ret;

	if (priv->supported_profiles && !(priv->supported_profiles & BIT(mode)))
		return -EOPNOTSUPP;

	if (enforce_ac_for_perf) {
		on_ac = nitro_is_ac_online();
		if (on_ac == 0 && (mode == NITRO_MODE_PERFORMANCE ||
				   mode == NITRO_MODE_TURBO ||
				   mode == NITRO_MODE_QUIET))
			return -EOPNOTSUPP;
	}

	if (mode == NITRO_MODE_QUIET || mode == NITRO_MODE_ECO)
		nitro_set_fan_speed_locked(priv, 0, 0);

	ret = gaming_set_misc(MISC_SETTING_OPERATION_MODE, mode);
	if (ret)
		return ret;

	if (mode != priv->max_perf_mode)
		priv->last_non_turbo_mode = mode;

	return 0;
}

static int nitro_pp_set(struct device *dev, enum platform_profile_option profile)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	u8 mode = 0;
	int ret;

	ret = nitro_pp_to_op_mode(profile, &mode);
	if (ret)
		return ret;

	mutex_lock(&priv->lock);
	ret = nitro_set_op_mode_locked(priv, mode);
	mutex_unlock(&priv->lock);
	return ret;
}

static const struct platform_profile_ops nitro_pp_ops = {
	.probe = nitro_pp_probe,
	.profile_get = nitro_pp_get,
	.profile_set = nitro_pp_set,
};

/* --------------------------------------------------------------------------
 * Hardware Monitoring (hwmon) — GetGamingSysInfo (Method 5)
 * -------------------------------------------------------------------------- */

static const u8 nitro_temp_sensor_ids[] = {
	SENSOR_CPU_TEMP,	/* temp1: CPU */
	SENSOR_GPU1_TEMP,	/* temp2: GPU */
	SENSOR_SYS_TEMP,	/* temp3: System */
};

static const char *const nitro_temp_labels[] = {
	"CPU",
	"GPU",
	"System",
};

static const u8 nitro_fan_sensor_ids[] = {
	SENSOR_CPU_FAN_RPM,	/* fan1: CPU Fan */
	SENSOR_GPU1_FAN_RPM,	/* fan2: GPU Fan */
	SENSOR_SYS1_FAN_RPM,	/* fan3: SYS1 Fan */
	SENSOR_GPU2_FAN_RPM,	/* fan4: GPU2 Fan */
};

static const char *const nitro_fan_labels[] = {
	"CPU Fan",
	"GPU Fan",
	"System Fan",
	"GPU2 Fan",
};

static umode_t nitro_hwmon_is_visible(const void *data,
				      enum hwmon_sensor_types type,
				      u32 attr, int channel)
{
	const struct nitrosense_priv *priv = data;
	u8 sensor_id;

	switch (type) {
	case hwmon_temp:
		if (channel >= ARRAY_SIZE(nitro_temp_sensor_ids))
			return 0;
		sensor_id = nitro_temp_sensor_ids[channel];
		break;
	case hwmon_fan:
		if (channel >= ARRAY_SIZE(nitro_fan_sensor_ids))
			return 0;
		sensor_id = nitro_fan_sensor_ids[channel];
		break;
	default:
		return 0;
	}

	if (priv->supported_sensors & BIT(sensor_id - 1))
		return 0444;

	return 0;
}

static int nitro_hwmon_read(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, long *val)
{
	u32 cmd = SYSINFO_CMD_SENSOR_READING;
	u64 res = 0;
	int ret;

	if (type == hwmon_temp && attr == hwmon_temp_input) {
		cmd |= FIELD_PREP(SYSINFO_SENSOR_INDEX_MASK,
				  nitro_temp_sensor_ids[channel]);
		ret = gaming_get_sys_info(cmd, &res);
		if (ret)
			return ret;
		*val = FIELD_GET(SYSINFO_SENSOR_VALUE_MASK, res) * 1000L;
		return 0;
	}

	if (type == hwmon_fan && attr == hwmon_fan_input) {
		cmd |= FIELD_PREP(SYSINFO_SENSOR_INDEX_MASK,
				  nitro_fan_sensor_ids[channel]);
		ret = gaming_get_sys_info(cmd, &res);
		if (ret)
			return ret;
		*val = FIELD_GET(SYSINFO_SENSOR_VALUE_MASK, res);
		return 0;
	}

	return -EOPNOTSUPP;
}

static int nitro_hwmon_read_string(struct device *dev,
				   enum hwmon_sensor_types type,
				   u32 attr, int channel, const char **str)
{
	if (type == hwmon_temp && attr == hwmon_temp_label &&
	    channel < ARRAY_SIZE(nitro_temp_labels)) {
		*str = nitro_temp_labels[channel];
		return 0;
	}
	if (type == hwmon_fan && attr == hwmon_fan_label &&
	    channel < ARRAY_SIZE(nitro_fan_labels)) {
		*str = nitro_fan_labels[channel];
		return 0;
	}
	return -EOPNOTSUPP;
}

static const struct hwmon_channel_info *const nitro_hwmon_info[] = {
	HWMON_CHANNEL_INFO(temp,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(fan,
			   HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	NULL
};

static const struct hwmon_ops nitro_hwmon_ops = {
	.is_visible = nitro_hwmon_is_visible,
	.read = nitro_hwmon_read,
	.read_string = nitro_hwmon_read_string,
};

static const struct hwmon_chip_info nitro_hwmon_chip = {
	.ops = &nitro_hwmon_ops,
	.info = nitro_hwmon_info,
};

/* --------------------------------------------------------------------------
 * Battery Health Control & USB Charging (APGeAction WMID_GUID5)
 * -------------------------------------------------------------------------- */

static int nitro_battery_health_get(u8 mode, int *enabled)
{
	struct battery_health_get_in in = {
		.battery_no = 1,
		.function_query = 1,
	};
	struct battery_health_get_out out;
	size_t out_len = sizeof(out);
	int ret;

	ret = nitro_wmi_call_buf(NITRO_WMI_BATTERY_GUID,
				 ACER_APGE_GET_BATTERY_HEALTH_MID,
				 &in, sizeof(in), &out, &out_len);
	if (ret || out_len < sizeof(out))
		return ret ? ret : -EPROTO;

	if (mode == BATTERY_FUNC_HEALTH_LIMITER)
		*enabled = out.function_status[0];
	else if (mode == BATTERY_FUNC_CALIBRATION)
		*enabled = out.function_status[1];
	else
		return -EINVAL;

	return 0;
}

static int nitro_battery_health_set(u8 func_mask, u8 status_val)
{
	struct battery_health_set_in in = {
		.battery_no = 1,
		.function_mask = func_mask,
		.function_status = status_val,
	};
	struct battery_health_set_out out;
	size_t out_len = sizeof(out);

	return nitro_wmi_call_buf(NITRO_WMI_BATTERY_GUID,
				  ACER_APGE_SET_BATTERY_HEALTH_MID,
				  &in, sizeof(in), &out, &out_len);
}

/* --------------------------------------------------------------------------
 * Sysfs Attributes (/sys/devices/platform/nitrosense/)
 * -------------------------------------------------------------------------- */

static ssize_t operation_mode_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	u8 mode = 0;
	int ret = gaming_get_misc(MISC_SETTING_OPERATION_MODE, &mode);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%u\n", mode);
}

static ssize_t operation_mode_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	u8 mode;
	int ret;

	if (kstrtou8(buf, 0, &mode))
		return -EINVAL;

	mutex_lock(&priv->lock);
	ret = nitro_set_op_mode_locked(priv, mode);
	mutex_unlock(&priv->lock);
	if (ret)
		return ret;

	if (priv->pp_dev)
		platform_profile_notify(priv->pp_dev);
	return count;
}
static DEVICE_ATTR_RW(operation_mode);

static ssize_t supported_profiles_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	u8 mask = 0;
	int ret = gaming_get_misc(MISC_SETTING_SUPPORTED_PROFILES, &mask);

	if (ret)
		return ret;
	return sysfs_emit(buf, "0x%02x\n", mask);
}
static DEVICE_ATTR_RO(supported_profiles);

static ssize_t supported_sensors_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%04llx\n", priv->supported_sensors);
}
static DEVICE_ATTR_RO(supported_sensors);

static ssize_t fan_speed_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	u64 cpu_res = 0, gpu_res = 0;
	int cpu_pct, gpu_pct;

	mutex_lock(&priv->lock);
	cpu_pct = priv->cached_cpu_fan_pct;
	gpu_pct = priv->cached_gpu_fan_pct;

	/* Query live WMI GetGamingFanSpeed (Method 17) when in custom mode */
	if (priv->cached_fan_mode == 2) {
		if (!nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
					ACER_GAMING_GET_FAN_SPEED_MID,
					FAN_INDEX_CPU, &cpu_res) &&
		    (cpu_res & 0xFF) == 0)
			cpu_pct = (cpu_res >> 8) & 0xFF;

		if (!nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
					ACER_GAMING_GET_FAN_SPEED_MID,
					FAN_INDEX_GPU, &gpu_res) &&
		    (gpu_res & 0xFF) == 0)
			gpu_pct = (gpu_res >> 8) & 0xFF;
	}
	mutex_unlock(&priv->lock);

	return sysfs_emit(buf, "%d,%d\n", cpu_pct, gpu_pct);
}

static ssize_t fan_speed_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	int cpu_pct, gpu_pct;
	int ret;

	if (sscanf(buf, "%d,%d", &cpu_pct, &gpu_pct) != 2)
		return -EINVAL;

	mutex_lock(&priv->lock);
	ret = nitro_set_fan_speed_locked(priv, cpu_pct, gpu_pct);
	mutex_unlock(&priv->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(fan_speed);

static ssize_t fan_mode_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	u64 res = 0;
	const char *mode_str = "auto";

	/* Try live WMI GetGamingFanBehavior (Method 15) with mask 0x09 (CPU+GPU) */
	if (!nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
				ACER_GAMING_GET_FAN_BEHAVIOR_MID,
				0x09, &res) && (res & 0xFF) == 0) {
		u8 cpu_beh = (res >> 8) & 0x03;
		u8 gpu_beh = (res >> 14) & 0x03;

		if (cpu_beh == 2 && gpu_beh == 2)
			mode_str = "max";
		else if (cpu_beh == 3 || gpu_beh == 3)
			mode_str = "custom";
		else
			mode_str = "auto";
	} else {
		mutex_lock(&priv->lock);
		if (priv->cached_fan_mode == 1)
			mode_str = "max";
		else if (priv->cached_fan_mode == 2)
			mode_str = "custom";
		mutex_unlock(&priv->lock);
	}

	return sysfs_emit(buf, "%s\n", mode_str);
}

static ssize_t fan_mode_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	int ret = -EINVAL;

	mutex_lock(&priv->lock);
	if (sysfs_streq(buf, "auto"))
		ret = nitro_set_fan_speed_locked(priv, 0, 0);
	else if (sysfs_streq(buf, "max") || sysfs_streq(buf, "turbo"))
		ret = nitro_set_fan_speed_locked(priv, 100, 100);
	mutex_unlock(&priv->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(fan_mode);

/*
 * LCD Overdrive — GetGamingProfile (Method 3) / SetGamingProfile (Method 1)
 * Verified from AcerHardwareService.exe 0x1400111f8 & AcerAgentService.exe 0x14003dd20:
 *   Get(0): status in byte 0, state in bits 48..55 (out >> 48)
 *   Set: on ? 0x0001000000000010ULL : 0x0000000000000010ULL
 */
static ssize_t lcd_overdrive_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	u64 res = 0;
	u8 val;
	int ret;

	ret = nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_GET_PROFILE_MID, 0, &res);
	if (ret || (res & 0xFF) != 0)
		return -ENODEV;

	val = (res >> 48) & 0xFF;
	if (val == 0xFF)
		return -EOPNOTSUPP;

	return sysfs_emit(buf, "%u\n", val ? 1 : 0);
}

static ssize_t lcd_overdrive_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	bool on;
	u64 arg;
	int ret;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	arg = on ? 0x0001000000000010ULL : 0x0000000000000010ULL;
	ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_SET_PROFILE_MID, arg, NULL);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(lcd_overdrive);

/*
 * Windows / Menu Key Lock — GetGamingProfile / SetGamingProfile
 * Verified from AcerAgentService.exe 0x14003c768 & 0x14003e297:
 *   Get(0): byte 3 (bits 24..31) == 1 means Windows Key ENABLED (unlocked),
 *           0 means Windows Key DISABLED (locked).
 *   Set: lock ? 0x00000002ULL (disable Win key) : 0x01000002ULL (enable Win key)
 */
static ssize_t win_key_lock_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	u64 res = 0;
	u8 enabled;
	int ret;

	ret = nitro_wmi_call_u32(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_GET_PROFILE_MID, 0, &res);
	if (ret || (res & 0xFF) != 0)
		return -ENODEV;

	enabled = (res >> 24) & 0xFF;
	return sysfs_emit(buf, "%d\n", enabled ? 0 : 1);
}

static ssize_t win_key_lock_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	bool lock;
	u64 arg;
	int ret;

	if (kstrtobool(buf, &lock))
		return -EINVAL;

	arg = lock ? 0x00000002ULL : 0x01000002ULL;
	ret = nitro_wmi_call_u64(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_SET_PROFILE_MID, arg, NULL);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(win_key_lock);

/*
 * Boot Animation & Sound — MiscSetting 0x06
 * Verified from AcerAgentService.exe 0x14003c359 & 0x14003dd80
 */
static ssize_t boot_animation_sound_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	u8 val = 0;
	int ret = gaming_get_misc(MISC_SETTING_BOOT_ANIM_SOUND, &val);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t boot_animation_sound_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t count)
{
	u8 val;
	int ret;

	if (kstrtou8(buf, 0, &val) || val > 3)
		return -EINVAL;

	ret = gaming_set_misc(MISC_SETTING_BOOT_ANIM_SOUND, val & 0x03);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(boot_animation_sound);

/*
 * Discrete GPU / MUX Switch — MiscSetting 0x09 (support) & 0x02 (get/set)
 * Verified from AcerHardwareService.exe 0x1400113a0 & AcerAgentService.exe 0x14003c309, 0x14003dd50
 */
static ssize_t dgpu_mux_supported_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", priv->dgpu_mux_supported);
}
static DEVICE_ATTR_RO(dgpu_mux_supported);

static ssize_t gpu_mode_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	u8 val = 0;
	int ret = gaming_get_misc(MISC_SETTING_GPU_MODE, &val);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t gpu_mode_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);
	u8 val;
	int ret;

	if (!priv->dgpu_mux_supported)
		return -EOPNOTSUPP;
	if (kstrtou8(buf, 0, &val) || val > 2)
		return -EINVAL;

	/* NitroSense 5.2.84 (0x14003dd57) increments val before shifting << 8 */
	ret = gaming_set_misc(MISC_SETTING_GPU_MODE, val + 1);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(gpu_mode);

/*
 * Keyboard Backlight 30s Timeout — APGeAction GetFunction/SetFunction
 * Verified from AcerAgentService.exe 0x14003c62b & 0x14003e107:
 *   Get(0x88401): ((out >> 40) & 0xFF) == 0x1E -> enabled
 *   Set: on ? 0x1E0000088402ULL : 0x000000088402ULL
 */
static ssize_t backlight_timeout_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	u64 res = 0;
	int ret;

	ret = nitro_wmi_call_u64(NITRO_WMI_APGE_ACTION_GUID,
				 ACER_APGE_GET_FUNCTION_MID, 0x88401, &res);
	if (ret || (res & 0xFF) != 0)
		return -ENODEV;

	return sysfs_emit(buf, "%d\n", ((res >> 40) & 0xFF) == 0x1E ? 1 : 0);
}

static ssize_t backlight_timeout_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	bool on;
	u64 arg;
	int ret;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	arg = on ? 0x1E0000088402ULL : 0x000000088402ULL;
	ret = nitro_wmi_call_u64(NITRO_WMI_APGE_ACTION_GUID,
				 ACER_APGE_SET_FUNCTION_MID, arg, NULL);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(backlight_timeout);

/*
 * USB Power-Off Charging — APGeAction GetFunction(0x04) / SetFunction
 * Values: 0 (Off), 10, 20, 30 (% battery cutoff)
 */
static ssize_t usb_charging_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	u64 res = 0;
	int ret, pct = -1;

	ret = nitro_wmi_call_u64(NITRO_WMI_APGE_ACTION_GUID,
				 ACER_APGE_GET_FUNCTION_MID, 0x04, &res);
	if (ret)
		return -ENODEV;

	switch (res) {
	case 663296:
		pct = 0;
		break;
	case 659200:
		pct = 10;
		break;
	case 1314560:
		pct = 20;
		break;
	case 1969920:
		pct = 30;
		break;
	default:
		pct = -1;
		break;
	}
	return sysfs_emit(buf, "%d\n", pct);
}

static ssize_t usb_charging_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	u8 val;
	u64 arg;
	int ret;

	if (kstrtou8(buf, 10, &val))
		return -EINVAL;

	switch (val) {
	case 0:
		arg = 663300;
		break;
	case 10:
		arg = 659204;
		break;
	case 20:
		arg = 1314564;
		break;
	case 30:
		arg = 1969924;
		break;
	default:
		return -EINVAL;
	}

	ret = nitro_wmi_call_u64(NITRO_WMI_APGE_ACTION_GUID,
				 ACER_APGE_SET_FUNCTION_MID, arg, NULL);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(usb_charging);

/*
 * Battery Limiter (80%) & Battery Calibration — APGeAction Methods 20 & 21
 */
static ssize_t battery_limiter_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	int enabled = 0;
	int ret = nitro_battery_health_get(BATTERY_FUNC_HEALTH_LIMITER, &enabled);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%d\n", enabled);
}

static ssize_t battery_limiter_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	bool on;
	int ret;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	ret = nitro_battery_health_set(BATTERY_FUNC_HEALTH_LIMITER, on ? 1 : 0);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(battery_limiter);

static ssize_t battery_calibration_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	int enabled = 0;
	int ret = nitro_battery_health_get(BATTERY_FUNC_CALIBRATION, &enabled);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%d\n", enabled);
}

static ssize_t battery_calibration_store(struct device *dev,
					 struct device_attribute *attr,
					 const char *buf, size_t count)
{
	bool on;
	int ret;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	ret = nitro_battery_health_set(BATTERY_FUNC_CALIBRATION, on ? 1 : 0);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(battery_calibration);

/*
 * AC Adapter Status & Battery Boost Status
 * Verified from AcerHardwareService.exe 0x1400168f2 & 0x140016a69
 */
static ssize_t ac_status_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", nitro_is_ac_online());
}
static DEVICE_ATTR_RO(ac_status);

static ssize_t battery_boost_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	u64 res = 0;
	int ret = gaming_get_sys_info(SYSINFO_CMD_BATTERY_BOOST, &res);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%d\n", ((res >> 40) & 0xFF) == 1 ? 1 : 0);
}
static DEVICE_ATTR_RO(battery_boost);

/*
 * EC Keyboard Backlight / RGB Effect — SetGamingKBBacklight (Method 20)
 * Verified from AcerECKeyboardController.dll::SetMode (0x1800064b5..0x1800064e0):
 *   16-byte buffer: [mode, speed, brightness, 0, direction, R, G, B, 0x03, 0x01, 0..0]
 * Write format: "mode speed brightness direction r g b"
 */
static ssize_t kb_backlight_mode_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	unsigned int mode, speed, brightness, direction, r, g, b;
	u8 payload[16] = { 0 };
	int ret;

	if (sscanf(buf, "%u %u %u %u %u %u %u",
		   &mode, &speed, &brightness, &direction, &r, &g, &b) != 7)
		return -EINVAL;

	if (brightness > 100 || r > 255 || g > 255 || b > 255)
		return -EINVAL;

	payload[0] = mode & 0xFF;
	payload[1] = speed & 0xFF;
	payload[2] = brightness & 0xFF;
	payload[3] = 0x00;
	payload[4] = direction & 0xFF;
	payload[5] = r & 0xFF;
	payload[6] = g & 0xFF;
	payload[7] = b & 0xFF;
	payload[8] = 0x03;
	payload[9] = 0x01;

	ret = nitro_wmi_call_buf(NITRO_WMI_GAMING_GUID,
				 ACER_GAMING_SET_KB_BACKLIGHT_MID,
				 payload, sizeof(payload), NULL, NULL);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(kb_backlight_mode);

/*
 * Last WMI Event (pollable via sysfs_notify for userspace daemon)
 */
static ssize_t last_event_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct nitrosense_priv *priv = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%08x\n", priv->last_event_code);
}
static DEVICE_ATTR_RO(last_event);

static struct attribute *nitrosense_attrs[] = {
	&dev_attr_operation_mode.attr,
	&dev_attr_supported_profiles.attr,
	&dev_attr_supported_sensors.attr,
	&dev_attr_fan_speed.attr,
	&dev_attr_fan_mode.attr,
	&dev_attr_lcd_overdrive.attr,
	&dev_attr_win_key_lock.attr,
	&dev_attr_boot_animation_sound.attr,
	&dev_attr_dgpu_mux_supported.attr,
	&dev_attr_gpu_mode.attr,
	&dev_attr_backlight_timeout.attr,
	&dev_attr_usb_charging.attr,
	&dev_attr_battery_limiter.attr,
	&dev_attr_battery_calibration.attr,
	&dev_attr_ac_status.attr,
	&dev_attr_battery_boost.attr,
	&dev_attr_kb_backlight_mode.attr,
	&dev_attr_last_event.attr,
	NULL
};

static const struct attribute_group nitrosense_attr_group = {
	.attrs = nitrosense_attrs,
};

/* --------------------------------------------------------------------------
 * WMI Event Handling (APGeEvent — 676AA15E-6A47-4D9F-A2CC-1E6D18D14026)
 * -------------------------------------------------------------------------- */

static void nitro_cycle_thermal_profile(struct nitrosense_priv *priv)
{
	static const u8 order[] = {
		NITRO_MODE_ECO,
		NITRO_MODE_QUIET,
		NITRO_MODE_BALANCED,
		NITRO_MODE_PERFORMANCE,
		NITRO_MODE_TURBO,
	};
	u8 cur = 0, next;
	int i, idx = -1, on_ac;

	mutex_lock(&priv->lock);
	if (gaming_get_misc(MISC_SETTING_OPERATION_MODE, &cur)) {
		mutex_unlock(&priv->lock);
		return;
	}

	on_ac = nitro_is_ac_online();
	for (i = 0; i < ARRAY_SIZE(order); i++) {
		if (order[i] == cur) {
			idx = i;
			break;
		}
	}

	for (i = 1; i <= ARRAY_SIZE(order); i++) {
		next = order[(idx + i) % ARRAY_SIZE(order)];
		if (!(priv->supported_profiles & BIT(next)))
			continue;
		if (enforce_ac_for_perf && on_ac == 0 &&
		    (next == NITRO_MODE_PERFORMANCE ||
		     next == NITRO_MODE_TURBO ||
		     next == NITRO_MODE_QUIET))
			continue;
		if (!nitro_set_op_mode_locked(priv, next))
			break;
	}
	mutex_unlock(&priv->lock);

	if (priv->pp_dev)
		platform_profile_notify(priv->pp_dev);
	sysfs_notify(&priv->pdev->dev.kobj, NULL, "operation_mode");
}

static void nitro_handle_wmi_event_obj(struct nitrosense_priv *priv,
				       union acpi_object *obj)
{
	struct nitro_wmi_event evt;

	if (!obj || obj->type != ACPI_TYPE_BUFFER ||
	    obj->buffer.length < sizeof(evt))
		return;

	memcpy(&evt, obj->buffer.pointer, sizeof(evt));

	priv->last_event_code = ((u32)evt.function << 24) |
				((u32)evt.key_num << 16) |
				evt.device_state;

	switch (evt.function) {
	case NITRO_EVT_HOTKEY:
		if (priv->input_dev)
			sparse_keymap_report_event(priv->input_dev,
						   evt.key_num, 1, true);
		break;
	case NITRO_EVT_TURBO_MODE_KEY:
		if (cycle_profile_on_key)
			nitro_cycle_thermal_profile(priv);
		break;
	case NITRO_EVT_AC_STATUS:
		sysfs_notify(&priv->pdev->dev.kobj, NULL, "ac_status");
		break;
	case NITRO_EVT_BATTERY_BOOST:
		sysfs_notify(&priv->pdev->dev.kobj, NULL, "battery_boost");
		break;
	case NITRO_EVT_CALIBRATION:
		sysfs_notify(&priv->pdev->dev.kobj, NULL, "battery_calibration");
		break;
	default:
		break;
	}

	sysfs_notify(&priv->pdev->dev.kobj, NULL, "last_event");
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
static void nitro_wmi_notify(union acpi_object *obj, void *context)
{
	struct nitrosense_priv *priv = context;

	nitro_handle_wmi_event_obj(priv, obj);
}
#else
static void nitro_wmi_notify(u32 value, void *context)
{
	struct nitrosense_priv *priv = context;
	struct acpi_buffer response = { ACPI_ALLOCATE_BUFFER, NULL };
	acpi_status status;

	status = wmi_get_event_data(value, &response);
	if (ACPI_FAILURE(status))
		return;

	nitro_handle_wmi_event_obj(priv, response.pointer);
	kfree(response.pointer);
}
#endif

/* --------------------------------------------------------------------------
 * Platform Driver Lifecycle
 * -------------------------------------------------------------------------- */

static int nitrosense_probe(struct platform_device *pdev)
{
	struct nitrosense_priv *priv;
	u64 sysinfo = 0;
	u8 dgpu_sup = 0;
	int ret;

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->pdev = pdev;
	mutex_init(&priv->lock);
	platform_set_drvdata(pdev, priv);
	g_nitro = priv;

	/* Query supported sensors */
	if (!gaming_get_sys_info(SYSINFO_CMD_SUPPORTED_SENSORS, &sysinfo)) {
		priv->supported_sensors =
			FIELD_GET(SYSINFO_SUPPORTED_SENSORS_MASK, sysinfo);
		dev_info(&pdev->dev, "Supported sensors mask: 0x%04llx\n",
			 priv->supported_sensors);
	}

	/* Query discrete GPU MUX switch capability (MiscSetting 0x09) */
	if (!gaming_get_misc(MISC_SETTING_DGPU_SUPPORT, &dgpu_sup))
		priv->dgpu_mux_supported = dgpu_sup ? 1 : 0;

	/* Register hwmon */
	if (priv->supported_sensors) {
		priv->hwmon_dev = devm_hwmon_device_register_with_info(
			&pdev->dev, DRIVER_NAME, priv, &nitro_hwmon_chip, NULL);
		if (IS_ERR(priv->hwmon_dev)) {
			dev_warn(&pdev->dev, "hwmon registration failed: %ld\n",
				 PTR_ERR(priv->hwmon_dev));
			priv->hwmon_dev = NULL;
		}
	}

	/* Register platform_profile */
	priv->pp_dev = devm_platform_profile_register(
		&pdev->dev, DRIVER_NAME, priv, &nitro_pp_ops);
	if (IS_ERR(priv->pp_dev)) {
		dev_warn(&pdev->dev, "platform_profile registration failed: %ld\n",
			 PTR_ERR(priv->pp_dev));
		priv->pp_dev = NULL;
	}

	/* Register sysfs group */
	ret = sysfs_create_group(&pdev->dev.kobj, &nitrosense_attr_group);
	if (ret)
		return ret;

	/* Setup hotkey input device & WMI event notifications */
	if (wmi_has_guid(NITRO_WMI_EVENT_GUID)) {
		priv->input_dev = devm_input_allocate_device(&pdev->dev);
		if (priv->input_dev) {
			priv->input_dev->name = "Acer NitroSense WMI hotkeys";
			priv->input_dev->phys = "wmi/nitrosense";
			priv->input_dev->id.bustype = BUS_HOST;
			if (!sparse_keymap_setup(priv->input_dev, nitro_keymap, NULL) &&
			    !input_register_device(priv->input_dev)) {
				acpi_status st = wmi_install_notify_handler(
					NITRO_WMI_EVENT_GUID, nitro_wmi_notify, priv);
				if (ACPI_SUCCESS(st)) {
					priv->wmi_event_registered = true;
				} else if (allow_coexist) {
					dev_warn(&pdev->dev,
						 "WMI event GUID already owned (linuwu_sense/acer_wmi loaded); sysfs & hwmon controls active without hotkeys\n");
				} else {
					sysfs_remove_group(&pdev->dev.kobj, &nitrosense_attr_group);
					return -EBUSY;
				}
			}
		}
	}

	dev_info(&pdev->dev, "Acer NitroSense WMI driver v%s loaded (product: %s)\n",
		 DRIVER_VERSION,
		 dmi_get_system_info(DMI_PRODUCT_NAME) ?: "unknown");
	return 0;
}

static void nitrosense_remove(struct platform_device *pdev)
{
	struct nitrosense_priv *priv = platform_get_drvdata(pdev);

	if (priv->wmi_event_registered)
		wmi_remove_notify_handler(NITRO_WMI_EVENT_GUID);

	sysfs_remove_group(&pdev->dev.kobj, &nitrosense_attr_group);
	g_nitro = NULL;
}

static struct platform_driver nitrosense_driver = {
	.driver = {
		.name = DRIVER_NAME,
	},
	.probe = nitrosense_probe,
	.remove = nitrosense_remove,
};

static struct platform_device *nitrosense_pdev;

static int __init nitrosense_init(void)
{
	int ret;

	if (!wmi_has_guid(NITRO_WMI_GAMING_GUID)) {
		pr_err("AcerGamingFunction WMI GUID (%s) not found\n",
		       NITRO_WMI_GAMING_GUID);
		return -ENODEV;
	}

	ret = platform_driver_register(&nitrosense_driver);
	if (ret)
		return ret;

	nitrosense_pdev = platform_device_register_simple(DRIVER_NAME, -1, NULL, 0);
	if (IS_ERR(nitrosense_pdev)) {
		platform_driver_unregister(&nitrosense_driver);
		return PTR_ERR(nitrosense_pdev);
	}

	return 0;
}

static void __exit nitrosense_exit(void)
{
	platform_device_unregister(nitrosense_pdev);
	platform_driver_unregister(&nitrosense_driver);
}

module_init(nitrosense_init);
module_exit(nitrosense_exit);

MODULE_AUTHOR("Clean-room Linux port from Acer NitroSense 5.2.84");
MODULE_DESCRIPTION("Acer NitroSense WMI/EC Hardware Control Driver (ANV15-41 & Gaming WMI)");
MODULE_LICENSE("GPL");
MODULE_VERSION(DRIVER_VERSION);
MODULE_ALIAS("wmi:" NITRO_WMI_GAMING_GUID);
