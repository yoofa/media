/*
 *  Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 *  Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.media;

import org.jni_zero.CalledByNative;
import org.jni_zero.JniType;

import java.nio.ByteBuffer;

/**
 * Audio sink interface called from native code via JNI.
 *
 * <p>This corresponds to the native C++ {@code AudioTrack} interface. The native {@code
 * JavaAudioTrack} calls these methods through JNI to control audio output on Android.
 *
 * <p>Implementations should wrap a platform audio sink (e.g., {@link android.media.AudioTrack}) and
 * handle PCM streaming. Future implementations may support offload or tunnel audio modes.
 *
 * @see DefaultAudioSink
 */
public interface AudioSink {

    /** Audio encoding constants matching native audio_format_t PCM sub-types. */
    int ENCODING_PCM_16BIT = 1;

    int ENCODING_PCM_FLOAT = 2;
    int ENCODING_PCM_8BIT = 3;
    int ENCODING_PCM_32BIT = 4;

    /** Compressed audio encoding constants for passthrough/offload. */
    int ENCODING_AC3 = 10;

    int ENCODING_E_AC3 = 11;
    int ENCODING_DTS = 12;
    int ENCODING_DTS_HD = 13;
    int ENCODING_AAC_LC = 14;
    int ENCODING_DOLBY_TRUEHD = 15;
    int ENCODING_E_AC3_JOC = 16;
    int ENCODING_AC4 = 17;

    /** Opens the output using the requested format, session and synchronization mode. */
    @CalledByNative
    boolean open(@JniType("ave::media::AudioConfig") AudioConfig config);

    /**
     * Write audio data to the track.
     *
     * @param data Audio data buffer.
     * @param size Number of bytes to write.
     * @param block If true, block until all bytes are consumed (or an error occurs). If false,
     *     write what fits immediately and return.
     * @return Number of bytes actually written, or negative on error.
     */
    @CalledByNative
    int write(ByteBuffer data, int size, boolean block);

    /** Writes audio data with its media presentation timestamp in nanoseconds. */
    @CalledByNative
    default int write(ByteBuffer data, int size, boolean block, long timestampNs) {
        return android.media.AudioTrack.ERROR_INVALID_OPERATION;
    }

    /** Return false if the current output cannot apply this speed without changing pitch. */
    @CalledByNative
    default boolean setPlaybackRate(float rate) {
        return rate == 1f;
    }

    /** Starts playback and returns whether the track entered the playing state. */
    @CalledByNative
    boolean start();

    /** Stop playback and reset position. */
    @CalledByNative
    void stop();

    /** Flush buffered data. */
    @CalledByNative
    void flush();

    /** Pause playback. */
    @CalledByNative
    void pause();

    /** Close the track and release resources. */
    @CalledByNative
    void close();

    /**
     * @return true if the track is open and ready to accept data.
     */
    @CalledByNative
    boolean isReady();

    /**
     * @return Buffer size in bytes.
     */
    @CalledByNative
    int getBufferSize();

    /**
     * @return Sample rate in Hz.
     */
    @CalledByNative
    int getSampleRate();

    /**
     * @return Number of audio channels.
     */
    @CalledByNative
    int getChannelCount();

    /**
     * @return Estimated latency in milliseconds.
     */
    @CalledByNative
    int getLatency();

    /**
     * @return Estimated duration of audio data buffered but not yet played, in microseconds.
     */
    @CalledByNative
    long getBufferDurationUs();

    /**
     * Retrieves the playback timestamp: the frame position and the system clock nanosecond time at
     * which that position was observed.
     *
     * @param framePosition long[1] output: frame position played since open.
     * @param nanoTime long[1] output: CLOCK_MONOTONIC nanoseconds for that position.
     * @return quality: 0 unavailable, 1 estimated, 2 precise. Position is in PCM frames, with a new
     *     epoch after open, stop or flush. Implementations extend wrapping platform counters before
     *     returning.
     */
    @CalledByNative
    int getTimestamp(long[] framePosition, long[] nanoTime);
}
