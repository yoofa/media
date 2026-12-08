/*
 *  Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 *  Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.media;

import org.jni_zero.CalledByNative;

/**
 * Immutable snapshot of the native AudioConfig. Format and layout use the native enum values.
 * Channel count and AudioSink encoding are derived from them for Android playback.
 */
public final class AudioConfig {
    public final int sampleRate;
    public final int channelLayout;
    public final int format;
    public final OffloadInfo offloadInfo;
    public final int frameSize;
    public final boolean hwAvSync;
    public final int audioSessionId;
    public final int channelCount;
    public final int encoding;

    @CalledByNative
    private AudioConfig(
            int sampleRate,
            int channelLayout,
            int format,
            OffloadInfo offloadInfo,
            int frameSize,
            boolean hwAvSync,
            int audioSessionId,
            int channelCount,
            int encoding) {
        this.sampleRate = sampleRate;
        this.channelLayout = channelLayout;
        this.format = format;
        this.offloadInfo = offloadInfo;
        this.frameSize = frameSize;
        this.hwAvSync = hwAvSync;
        this.audioSessionId = audioSessionId;
        this.channelCount = channelCount;
        this.encoding = encoding;
    }

    /** Native AudioOffloadInfo for this output. */
    public static final class OffloadInfo {
        public final int version;
        public final int size;
        public final int sampleRate;
        public final int channelLayout;
        public final int format;
        public final int bitRate;
        public final long durationUs;
        public final boolean hasVideo;
        public final boolean isStreaming;
        public final int bitWidth;
        public final int offloadBufferSize;
        public final int contentId;
        public final int syncId;

        @CalledByNative
        private OffloadInfo(
                int version,
                int size,
                int sampleRate,
                int channelLayout,
                int format,
                int bitRate,
                long durationUs,
                boolean hasVideo,
                boolean isStreaming,
                int bitWidth,
                int offloadBufferSize,
                int contentId,
                int syncId) {
            this.version = version;
            this.size = size;
            this.sampleRate = sampleRate;
            this.channelLayout = channelLayout;
            this.format = format;
            this.bitRate = bitRate;
            this.durationUs = durationUs;
            this.hasVideo = hasVideo;
            this.isStreaming = isStreaming;
            this.bitWidth = bitWidth;
            this.offloadBufferSize = offloadBufferSize;
            this.contentId = contentId;
            this.syncId = syncId;
        }
    }
}
