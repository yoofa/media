# Android MediaCodec 的 Codec-Specific Data

`MediaMeta::private_data()` 保存解封装得到的 codec 配置。[Android NDK 适配层](android_ndk_media_codec.cc) 在调用 `AMediaCodec_configure()` 前把它转换成 `AMediaFormat` 的 `csd-0`、`csd-1`、`csd-2`。MediaCodec 会在 `start()` 时自动提交这组缓冲区。若选择手动提交，则应在 `start()` 之后、第一帧之前按顺序提交，并设置 `BUFFER_FLAG_CODEC_CONFIG`。配置时已传入的 CSD 无需重复入队。[Android MediaCodec 官方文档](https://developer.android.com/reference/android/media/MediaCodec#CSD)

## 各格式的缓冲区

| 格式 | `csd-0` | `csd-1` | `csd-2` | AVE 当前实现 |
| --- | --- | --- | --- | --- |
| AAC | ESDS 中的解码器配置 `AudioSpecificConfig` | — | — | MP4 提取 ESDS 的解码器配置，内置 TS 的 ADTS 和 LATM 路径生成或提取 ASC，Android 适配层直接传入。 |
| Vorbis | Identification 包 | Setup 包 | — | Matroska 和 FFmpeg 统一使用 `audio/vorbis`。Android 适配层按 Xiph lacing 拆包并跳过 Comment 包。 |
| Opus | `OpusHead` | Pre-skip，纳秒 | Seek pre-roll，纳秒 | MP4 解封装时把 `dOps` 转成 `OpusHead`。Matroska 读取 `CodecDelay` 和 `SeekPreRoll`，FFmpeg 路径也传递已知的时间参数。Android 适配层生成三个 CSD 缓冲区。 |
| FLAC | `fLaC` 标记、完整 STREAMINFO 块，以及可选的其他 metadata 块 | — | — | 裸 STREAMINFO 和 MP4 `dfLa` 的 STREAMINFO 块在适配层组装成 42 字节的 CSD。已有完整 `fLaC` 头的配置直接传入。裸 FLAC 和 MP4 中的 FLAC 均已在 `c2.android.flac.decoder` 上验证。 |
| MPEG-4 Visual | ESDS 中的解码器配置 | — | — | MP4 提取 ESDS 的解码器配置，Android 适配层直接传入。 |
| H.264 / AVC | Annex B SPS | Annex B PPS | — | `avcC` 会拆为 SPS 和 PPS。已经是 Annex B 的配置整体传入 `csd-0`，各设备对这一路径的兼容性尚未验证。 |
| H.265 / HEVC | 同一个缓冲区中的 Annex B VPS、SPS 和 PPS | — | — | `hvcC` 会转换为 Annex B 并写入 `csd-0`。已经是 Annex B 的配置直接传入。 |
| VP9 | 可选的 VP9 `CodecPrivate` | — | — | 有 `CodecPrivate` 时直接传入。MP4 的 `vpcC` 当前只提取 profile，未生成可选的 VP9 CSD。 |
| AV1 | 可选的 `AV1CodecConfigurationRecord` | — | — | MP4 提取 `av1C` 的配置记录并直接传入。其他解封装器提供的 private data 也会直接传入。 |
| AV2 | `av2C` 的 `config_obu[]`，含 Sequence Header。每个 OBU 由 LEB128 长度、OBU 头和载荷组成 | — | — | **缺失。** AVE 尚无 AV2 的 CodecId、MIME 或 MP4 配置解析。 |

- Opus 的两个时间字段都是 64 位无符号整数，按本机字节序编码。已知容器延迟时，`csd-1` 使用这个延迟，否则按 48 kHz 将 `OpusHead` 的 pre-skip 换算为纳秒。容器未提供 seek pre-roll 时，`csd-2` 使用 80 ms。
- AVC 和 HEVC 的每个参数集使用 `00 00 00 01` 起始码。官方表也给 AAC 和 MPEG-4 Visual 的 ESDS 项加了起始码脚注，但 AOSP 的 `convertMetaDataToMessage()` 直接复制 ESDS 的解码器配置到 `csd-0`。AVE 采用同样的传法，AAC 传裸 ASC，MPEG-4 Visual 保留其配置数据自身的格式。[Android MediaCodec 官方文档](https://developer.android.com/reference/android/media/MediaCodec#CSD)
- AV2 的 `av2C` 配置需要提交 CSD。`config_obu[]` 从配置盒头之后开始，排除 `reserved1` 和 `config_obus_count_minus1`。如果是 `av2c` 样本入口，Sequence Header 随样本送入。CSD 和样本均不包含 Temporal Delimiter OBU。[Android MediaCodec 官方文档](https://developer.android.com/reference/android/media/MediaCodec#CSD)

## 相关的输入和重启路径

- AVC 和 HEVC 的样本也可能需要从长度前缀转换为 Annex B。`QueueInputBuffer()` 当前只处理 4 字节长度前缀，1 和 2 字节长度的样本仍有缺口。这与参数集的 CSD 转换是两处独立的处理。
- Android Vorbis 输入包末尾需要本机字节序的 32 位有效样本计数。当前适配层附加 `-1`，表示解封装路径未提供此计数。
- MediaCodec 在首次输出前执行 `flush()` 时可能丢失 CSD。[Android NDK 适配层](android_ndk_media_codec.cc) 的直接 `Flush()` 没有补送 CSD。AVP 当前在 seek 时重新创建并配置 codec，随后由 `start()` 自动提交配置。[Android MediaCodec 官方文档](https://developer.android.com/reference/android/media/MediaCodec#CSD)
