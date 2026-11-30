/* Bruce's entry to the vendored rtl_433 decoders: the device list and
 * run_ook_demods() from r_api.c, without the SDR, flex decoders or outputs. */

#include "rtl_433_lite.h"

#include <limits.h>
#include <stddef.h>

#include "pulse_slicer.h"
#include "r_device.h"

extern r_device const ambient_weather, esperanza_ews, ft004b, generic_motion, generic_remote, gt_wt_02, hcs200, ht680,
    infactory, kedsum, kerui, newkaku, nexa, nexus, nexus_sauna, prologue, proove, quhwa, rubicson, s3318p,
    silvercrest, springfield, tfa_twin_plus_303049, visonic_powercode, waveman, wssensor, X10_RF, x10_sec;

static r_device const *const rtl_433_lite__devices[] = {
    &ambient_weather, &esperanza_ews, &ft004b, &generic_motion, &generic_remote, &gt_wt_02, &hcs200, &ht680,
    &infactory, &kedsum, &kerui, &newkaku, &nexa, &nexus, &nexus_sauna, &prologue, &proove, &quhwa, &rubicson,
    &s3318p, &silvercrest, &springfield, &tfa_twin_plus_303049, &visonic_powercode, &waveman, &wssensor, &X10_RF,
    &x10_sec,
};

typedef struct {
    rtl_433_lite_output_fn output;
    void *context;
} rtl_433_lite_sink_t;

static void rtl_433_lite__output(r_device *decoder, data_t *data) {
    rtl_433_lite_sink_t *sink = decoder->output_ctx;
    sink->output(sink->context, decoder->name, data);
}

static void rtl_433_lite__log(r_device *decoder, int level, data_t *data) {
    (void)decoder;
    (void)level;
    data_free(data);
}

static int rtl_433_lite__slice(pulse_data_t const *pulses, r_device *device) {
    switch (device->modulation) {
    case OOK_PULSE_PCM: return pulse_slicer_pcm(pulses, device);
    case OOK_PULSE_PPM: return pulse_slicer_ppm(pulses, device);
    case OOK_PULSE_PWM: return pulse_slicer_pwm(pulses, device);
    case OOK_PULSE_MANCHESTER_ZEROBIT: return pulse_slicer_manchester_zerobit(pulses, device);
    case OOK_PULSE_PIWM_RAW: return pulse_slicer_piwm_raw(pulses, device);
    case OOK_PULSE_PIWM_DC: return pulse_slicer_piwm_dc(pulses, device);
    case OOK_PULSE_DMC: return pulse_slicer_dmc(pulses, device);
    case OOK_PULSE_PWM_OSV1: return pulse_slicer_osv1(pulses, device);
    case OOK_PULSE_NRZS: return pulse_slicer_nrzs(pulses, device);
    case OOK_PULSE_RZI: return pulse_slicer_rzi(pulses, device);
    default: return 0;
    }
}

int rtl_433_lite_decode(pulse_data_t const *pulses, rtl_433_lite_output_fn output, void *context) {
    rtl_433_lite_sink_t sink = {output, context};
    size_t count = sizeof(rtl_433_lite__devices) / sizeof(rtl_433_lite__devices[0]);
    int events = 0;
    for (unsigned priority = 0; events == 0 && priority < UINT_MAX;) {
        unsigned next = UINT_MAX;
        for (size_t i = 0; i < count; ++i) {
            r_device const *template = rtl_433_lite__devices[i];
            if (template->priority > priority && template->priority < next) next = template->priority;
            if (template->priority != priority) continue;
            r_device device = *template;
            device.output_fn = rtl_433_lite__output;
            device.log_fn = rtl_433_lite__log;
            device.output_ctx = &sink;
            events += rtl_433_lite__slice(pulses, &device);
        }
        priority = next;
    }
    return events;
}
