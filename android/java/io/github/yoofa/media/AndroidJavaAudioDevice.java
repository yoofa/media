/*
 *  Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 *  Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.media;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.os.Build;
import android.util.Log;

/**
 * Default {@link AudioDevice} implementation that creates {@link DefaultAudioSink} instances for
 * standard PCM playback.
 */
public class AndroidJavaAudioDevice implements AudioDevice {

    @Override
    public AudioSink createAudioSink() {
        return new DefaultAudioSink();
    }

    @Override
    public boolean isFormatSupported(AudioConfig config) {
        int androidEncoding = DefaultAudioSink.toAndroidEncoding(config.encoding);
        if (androidEncoding == AudioFormat.ENCODING_INVALID
                || config.sampleRate <= 0
                || config.channelCount <= 0) {
            return false;
        }
        try {
            int mask = DefaultAudioSink.channelCountToMask(config.channelCount);
            if (!config.hwAvSync && !DefaultAudioSink.isCompressedEncoding(config.encoding)) {
                return AudioTrack.getMinBufferSize(config.sampleRate, mask, androidEncoding) > 0;
            }
            AudioFormat format =
                    DefaultAudioSink.buildFormat(config.sampleRate, mask, androidEncoding);
            AudioAttributes attrs = DefaultAudioSink.buildAttributes(config.hwAvSync);
            if (Build.VERSION.SDK_INT >= 33) {
                int support = AudioManager.getDirectPlaybackSupport(format, attrs);
                return config.hwAvSync
                        ? support != AudioManager.DIRECT_PLAYBACK_NOT_SUPPORTED
                        : (support & AudioManager.DIRECT_PLAYBACK_OFFLOAD_SUPPORTED) != 0;
            }
            return !config.hwAvSync
                    && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q
                    && AudioManager.isOffloadedPlaybackSupported(format, attrs);
        } catch (IllegalArgumentException e) {
            Log.w("AndroidJavaAudioDevice", "Invalid playback configuration", e);
            return false;
        }
    }
}
