// SPDX-License-Identifier: GPL-2.0-only
/*
 * CAF Q6 VoIP PCM front end for MSM8953.
 * Based on the downstream voice session and mixer interface.
 * Copyright (c) 2012-2019, The Linux Foundation. All rights reserved.
 */

#include <linux/init.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uio.h>
#include <sound/pcm.h>
#include <sound/soc.h>
#include <dsp/q6voice.h>

#include "platform_init.h"

#define VOIP_PCM_MODE		0x0c
#define VOIP_PERIODS		10
#define VOIP_MIN_PERIOD_BYTES	320
#define VOIP_MAX_PERIOD_BYTES	1920
#define VOIP_BUFFER_BYTES	(VOIP_PERIODS * VOIP_MAX_PERIOD_BYTES)
#define VOIP_FIFO_BYTES		32768

struct msm_voip_stream {
	DECLARE_KFIFO(fifo, u8, VOIP_FIFO_BYTES);
	spinlock_t lock;
	struct snd_pcm_substream *substream;
	unsigned int position;
	unsigned int buffer_bytes;
	unsigned int period_bytes;
	unsigned int rate;
	bool running;
	bool prepared;
};

static struct msm_voip_stream voip_streams[2];
static DEFINE_MUTEX(voip_mutex);
static bool voip_active;
static bool voip_reset;
static bool voip_dtx;

static const struct snd_pcm_hardware voip_hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000 |
		 SNDRV_PCM_RATE_32000 | SNDRV_PCM_RATE_48000,
	.rate_min = 8000,
	.rate_max = 48000,
	.channels_min = 1,
	.channels_max = 1,
	.buffer_bytes_max = VOIP_BUFFER_BYTES,
	.period_bytes_min = VOIP_MIN_PERIOD_BYTES,
	.period_bytes_max = VOIP_MAX_PERIOD_BYTES,
	.periods_min = VOIP_PERIODS,
	.periods_max = VOIP_PERIODS,
};

static u32 msm_voip_media_id(unsigned int rate)
{
	switch (rate) {
	case 8000:
		return VSS_MEDIA_ID_PCM_8_KHZ;
	case 16000:
		return VSS_MEDIA_ID_PCM_16_KHZ;
	case 32000:
		return VSS_MEDIA_ID_PCM_32_KHZ;
	case 48000:
		return VSS_MEDIA_ID_PCM_48_KHZ;
	default:
		return 0;
	}
}

static void msm_voip_capture(u8 *data, u32 len, u32 timestamp, void *unused)
{
	struct msm_voip_stream *stream = &voip_streams[SNDRV_PCM_STREAM_CAPTURE];
	struct snd_pcm_substream *substream;
	unsigned long flags;

	spin_lock_irqsave(&stream->lock, flags);
	substream = stream->substream;
	if (!substream || !stream->running || READ_ONCE(voip_reset) ||
	    len != stream->period_bytes) {
		spin_unlock_irqrestore(&stream->lock, flags);
		return;
	}

	if (kfifo_avail(&stream->fifo) < len) {
		spin_unlock_irqrestore(&stream->lock, flags);
		snd_pcm_stop_xrun(substream);
		return;
	}

	kfifo_in(&stream->fifo, data, len);
	stream->position = (stream->position + len) % stream->buffer_bytes;
	spin_unlock_irqrestore(&stream->lock, flags);
	snd_pcm_period_elapsed(substream);
}

static void msm_voip_playback(u8 *data, void *unused)
{
	struct msm_voip_stream *stream = &voip_streams[SNDRV_PCM_STREAM_PLAYBACK];
	struct snd_pcm_substream *substream;
	unsigned long flags;
	unsigned int len;
	u32 *size = (u32 *)data;

	*size = 0;
	spin_lock_irqsave(&stream->lock, flags);
	substream = stream->substream;
	len = stream->period_bytes;
	if (!substream || !stream->running || READ_ONCE(voip_reset) ||
	    kfifo_len(&stream->fifo) < len) {
		spin_unlock_irqrestore(&stream->lock, flags);
		return;
	}

	*size = kfifo_out(&stream->fifo, data + sizeof(*size), len);
	stream->position = (stream->position + len) % stream->buffer_bytes;
	spin_unlock_irqrestore(&stream->lock, flags);
	snd_pcm_period_elapsed(substream);
}

static void msm_voip_dsp_reset(u32 opcode, void *unused)
{
	int i;

	if (opcode != U32_MAX)
		return;

	WRITE_ONCE(voip_reset, true);
	for (i = 0; i < ARRAY_SIZE(voip_streams); i++) {
		struct snd_pcm_substream *substream;

		substream = READ_ONCE(voip_streams[i].substream);
		if (substream)
			snd_pcm_stop_xrun(substream);
	}
}

static void msm_voip_stop_session(void)
{
	if (!voip_active)
		return;

	voc_end_voice_call(voc_get_session_id(VOIP_SESSION_NAME));
	voc_register_mvs_cb(NULL, NULL, NULL, NULL);
	voip_active = false;
}

static int msm_voip_open(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];
	unsigned long flags;

	guard(mutex)(&voip_mutex);
	if (stream->substream)
		return -EBUSY;

	substream->runtime->hw = voip_hardware;
	spin_lock_irqsave(&stream->lock, flags);
	stream->substream = substream;
	spin_unlock_irqrestore(&stream->lock, flags);
	return 0;
}

static int msm_voip_close(struct snd_soc_component *component,
			  struct snd_pcm_substream *substream)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];
	unsigned long flags;

	guard(mutex)(&voip_mutex);
	spin_lock_irqsave(&stream->lock, flags);
	stream->running = false;
	stream->substream = NULL;
	stream->prepared = false;
	spin_unlock_irqrestore(&stream->lock, flags);

	msm_voip_stop_session();
	return 0;
}

static int msm_voip_prepare(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];
	struct msm_voip_stream *peer = &voip_streams[!substream->stream];
	struct snd_pcm_runtime *runtime = substream->runtime;
	unsigned int period = snd_pcm_lib_period_bytes(substream);
	unsigned long flags;
	u32 media_id = msm_voip_media_id(runtime->rate);
	int ret;

	if (!media_id || period != runtime->rate / 25)
		return -EINVAL;

	guard(mutex)(&voip_mutex);
	if (peer->prepared && peer->rate != runtime->rate)
		return -EINVAL;
	if (READ_ONCE(voip_reset))
		msm_voip_stop_session();

	spin_lock_irqsave(&stream->lock, flags);
	kfifo_reset(&stream->fifo);
	stream->rate = runtime->rate;
	stream->position = 0;
	stream->period_bytes = period;
	stream->buffer_bytes = snd_pcm_lib_buffer_bytes(substream);
	stream->running = false;
	stream->prepared = true;
	spin_unlock_irqrestore(&stream->lock, flags);

	if (!peer->prepared || voip_active)
		return 0;

	WRITE_ONCE(voip_reset, false);
	voc_config_vocoder(media_id, 0, VSS_NETWORK_ID_VOIP, voip_dtx, 0, 0);
	voc_register_mvs_cb(msm_voip_capture, msm_voip_playback, msm_voip_dsp_reset, NULL);
	ret = voc_start_voice_call(voc_get_session_id(VOIP_SESSION_NAME));
	if (ret) {
		stream->prepared = false;
		voc_register_mvs_cb(NULL, NULL, NULL, NULL);
		return ret;
	}

	voip_active = true;
	return 0;
}

static int msm_voip_trigger(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream, int cmd)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];

	guard(spinlock_irqsave)(&stream->lock);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		stream->running = true;
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		stream->running = false;
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t msm_voip_pointer(struct snd_soc_component *component,
					  struct snd_pcm_substream *substream)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];

	return bytes_to_frames(substream->runtime, READ_ONCE(stream->position));
}

static int msm_voip_copy(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream, int channel,
			 unsigned long pos, struct iov_iter *iter, unsigned long bytes)
{
	struct msm_voip_stream *stream = &voip_streams[substream->stream];
	unsigned long flags;
	unsigned int copied;
	bool playback = substream->stream == SNDRV_PCM_STREAM_PLAYBACK;
	int ret = 0;
	u8 *buffer;

	if (READ_ONCE(voip_reset))
		return -ENETRESET;
	if (!bytes || bytes > VOIP_BUFFER_BYTES)
		return -EINVAL;

	buffer = kmalloc(bytes, GFP_KERNEL);
	if (!buffer)
		return -ENOMEM;
	if (playback && !copy_from_iter_full(buffer, bytes, iter)) {
		ret = -EFAULT;
		goto free_buffer;
	}

	spin_lock_irqsave(&stream->lock, flags);
	copied = 0;
	if (playback && kfifo_avail(&stream->fifo) >= bytes)
		copied = kfifo_in(&stream->fifo, buffer, bytes);
	else if (!playback && kfifo_len(&stream->fifo) >= bytes)
		copied = kfifo_out(&stream->fifo, buffer, bytes);
	spin_unlock_irqrestore(&stream->lock, flags);

	if (copied != bytes)
		ret = -EPIPE;
	else if (!playback && copy_to_iter(buffer, bytes, iter) != bytes)
		ret = -EFAULT;

free_buffer:
	kfree(buffer);
	return ret;
}

static int msm_voip_mode_get(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	value->value.integer.value[0] = VOIP_PCM_MODE;
	return 0;
}

static int msm_voip_mode_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	return value->value.integer.value[0] == VOIP_PCM_MODE ? 0 : -EINVAL;
}

static int msm_voip_rate_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	/* The active HAL uses the PCM sample rate from hw_params. */
	return 0;
}

static int msm_voip_dtx_get(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	guard(mutex)(&voip_mutex);
	value->value.integer.value[0] = voip_dtx;
	return 0;
}

static int msm_voip_dtx_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	bool enabled = value->value.integer.value[0];
	bool changed;

	guard(mutex)(&voip_mutex);
	changed = enabled != voip_dtx;
	voip_dtx = enabled;
	return changed;
}

static int msm_voip_mute_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	long mute = value->value.integer.value[0];
	long ramp = value->value.integer.value[1];

	if (mute < 0 || mute > 1 || ramp < 0 || ramp > MAX_RAMP_DURATION)
		return -EINVAL;
	return voc_set_tx_mute(voc_get_session_id(VOIP_SESSION_NAME), TX_PATH, mute, ramp);
}

static int msm_voip_gain_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	long gain = value->value.integer.value[0];
	long ramp = value->value.integer.value[1];

	if (gain < 0 || gain > MAX_RAMP_DURATION || ramp < 0 || ramp > MAX_RAMP_DURATION)
		return -EINVAL;
	return voc_set_rx_vol_step(voc_get_session_id(VOIP_SESSION_NAME), RX_PATH, gain, ramp);
}

static const struct snd_kcontrol_new msm_voip_controls[] = {
	SOC_SINGLE_MULTI_EXT("Voip Tx Mute", SND_SOC_NOPM, 0, MAX_RAMP_DURATION,
			     0, 2, NULL, msm_voip_mute_put),
	SOC_SINGLE_MULTI_EXT("Voip Rx Gain", SND_SOC_NOPM, 0, MAX_RAMP_DURATION,
			     0, 2, NULL, msm_voip_gain_put),
	SOC_SINGLE_EXT("Voip Mode Config", SND_SOC_NOPM, 0, VOIP_PCM_MODE,
		       0, msm_voip_mode_get, msm_voip_mode_put),
	SOC_SINGLE_EXT("Voip Rate Config", SND_SOC_NOPM, 0, 48000,
		       0, NULL, msm_voip_rate_put),
	SOC_SINGLE_EXT("Voip Dtx Mode", SND_SOC_NOPM, 0, 1,
		       0, msm_voip_dtx_get, msm_voip_dtx_put),
};

static const struct snd_soc_component_driver msm_voip_component = {
	.name = "msm-pcm-voip-v2",
	.controls = msm_voip_controls,
	.num_controls = ARRAY_SIZE(msm_voip_controls),
	.open = msm_voip_open,
	.close = msm_voip_close,
	.prepare = msm_voip_prepare,
	.trigger = msm_voip_trigger,
	.pointer = msm_voip_pointer,
	.copy = msm_voip_copy,
};

static int msm_voip_probe(struct platform_device *pdev)
{
	int ret;

	if (!is_voc_initialized())
		return -EPROBE_DEFER;

	ret = voc_alloc_cal_shared_memory();
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "voice calibration unavailable\n");
	ret = voc_alloc_voip_shared_memory();
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "VoIP shared memory unavailable\n");

	return devm_snd_soc_register_component(&pdev->dev, &msm_voip_component, NULL, 0);
}

static const struct of_device_id msm_voip_of_match[] = {
	{ .compatible = "qcom,msm-voip-dsp" },
	{ }
};
MODULE_DEVICE_TABLE(of, msm_voip_of_match);

static struct platform_driver msm_voip_driver = {
	.probe = msm_voip_probe,
	.driver = {
		.name = "msm-voip-dsp",
		.of_match_table = msm_voip_of_match,
		.suppress_bind_attrs = true,
	},
};

int __init msm_pcm_voip_init(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(voip_streams); i++) {
		INIT_KFIFO(voip_streams[i].fifo);
		spin_lock_init(&voip_streams[i].lock);
	}
	return platform_driver_register(&msm_voip_driver);
}

void msm_pcm_voip_exit(void)
{
	platform_driver_unregister(&msm_voip_driver);
}
