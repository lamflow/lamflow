// ffmpeg_runtime.hpp — runtime-loaded FFmpeg API for Python kernel plugins.
//
// The plugins are compiled against FFmpeg 7.x headers but intentionally have no
// link-time FFmpeg dependency. Missing or incompatible system libraries become a
// normal plugin-registration error instead of preventing `import lamflow`.
#ifndef LAMFLOW_CPP_PLUGINS_FFMPEG_RUNTIME_HPP_
#define LAMFLOW_CPP_PLUGINS_FFMPEG_RUNTIME_HPP_

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace lamflow::ffmpeg_runtime {

#define LAMFLOW_FFMPEG_RUNTIME_DECLARE(name) inline decltype(&::name) name = nullptr;

LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_channel_layout_copy)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_channel_layout_compare)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_channel_layout_default)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_channel_layout_uninit)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_dict_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_buffer_ref)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_buffer_unref)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_frame_alloc)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_frame_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_frame_get_buffer)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_frame_make_writable)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_frame_ref)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_hwdevice_ctx_create)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_hwdevice_find_type_by_name)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_hwframe_map)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_hwframe_transfer_data)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_freep)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_get_bytes_per_sample)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_malloc)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_opt_set)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_packet_alloc)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_packet_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_packet_rescale_ts)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_packet_unref)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_rescale_q)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_rescale_q_rnd)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_rescale_rnd)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_sample_fmt_is_planar)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_samples_set_silence)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_strerror)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avio_alloc_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avio_context_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avio_flush)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avutil_version)

LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_alloc_context3)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_find_decoder)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_find_encoder)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_find_encoder_by_name)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_free_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_get_hw_config)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_open2)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_parameters_copy)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_parameters_from_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_parameters_to_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_receive_frame)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_receive_packet)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_send_frame)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_send_packet)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_version)
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avcodec_get_supported_config)
#endif

LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_find_best_stream)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_find_input_format)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_interleaved_write_frame)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_read_frame)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(av_write_trailer)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_alloc_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_alloc_output_context2)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_close_input)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_find_stream_info)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_free_context)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_new_stream)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_open_input)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_write_header)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avformat_version)

LAMFLOW_FFMPEG_RUNTIME_DECLARE(avdevice_register_all)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(avdevice_version)

LAMFLOW_FFMPEG_RUNTIME_DECLARE(swr_alloc_set_opts2)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swr_convert)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swr_free)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swr_get_delay)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swr_init)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swresample_version)

LAMFLOW_FFMPEG_RUNTIME_DECLARE(sws_freeContext)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(sws_getContext)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(sws_scale)
LAMFLOW_FFMPEG_RUNTIME_DECLARE(swscale_version)

#undef LAMFLOW_FFMPEG_RUNTIME_DECLARE

bool Load();
const char* LastError();

}  // namespace lamflow::ffmpeg_runtime

#ifndef LAMFLOW_FFMPEG_RUNTIME_NO_ALIASES
#define av_channel_layout_copy lamflow::ffmpeg_runtime::av_channel_layout_copy
#define av_channel_layout_compare \
  lamflow::ffmpeg_runtime::av_channel_layout_compare
#define av_channel_layout_default lamflow::ffmpeg_runtime::av_channel_layout_default
#define av_channel_layout_uninit lamflow::ffmpeg_runtime::av_channel_layout_uninit
#define av_dict_free lamflow::ffmpeg_runtime::av_dict_free
#define av_buffer_ref lamflow::ffmpeg_runtime::av_buffer_ref
#define av_buffer_unref lamflow::ffmpeg_runtime::av_buffer_unref
#define av_frame_alloc lamflow::ffmpeg_runtime::av_frame_alloc
#define av_frame_free lamflow::ffmpeg_runtime::av_frame_free
#define av_frame_get_buffer lamflow::ffmpeg_runtime::av_frame_get_buffer
#define av_frame_make_writable lamflow::ffmpeg_runtime::av_frame_make_writable
#define av_frame_ref lamflow::ffmpeg_runtime::av_frame_ref
#define av_hwdevice_ctx_create lamflow::ffmpeg_runtime::av_hwdevice_ctx_create
#define av_hwdevice_find_type_by_name lamflow::ffmpeg_runtime::av_hwdevice_find_type_by_name
#define av_hwframe_map lamflow::ffmpeg_runtime::av_hwframe_map
#define av_hwframe_transfer_data lamflow::ffmpeg_runtime::av_hwframe_transfer_data
#define av_free lamflow::ffmpeg_runtime::av_free
#define av_freep lamflow::ffmpeg_runtime::av_freep
#define av_get_bytes_per_sample lamflow::ffmpeg_runtime::av_get_bytes_per_sample
#define av_malloc lamflow::ffmpeg_runtime::av_malloc
#define av_opt_set lamflow::ffmpeg_runtime::av_opt_set
#define av_packet_alloc lamflow::ffmpeg_runtime::av_packet_alloc
#define av_packet_free lamflow::ffmpeg_runtime::av_packet_free
#define av_packet_rescale_ts lamflow::ffmpeg_runtime::av_packet_rescale_ts
#define av_packet_unref lamflow::ffmpeg_runtime::av_packet_unref
#define av_rescale_q lamflow::ffmpeg_runtime::av_rescale_q
#define av_rescale_q_rnd lamflow::ffmpeg_runtime::av_rescale_q_rnd
#define av_rescale_rnd lamflow::ffmpeg_runtime::av_rescale_rnd
#define av_sample_fmt_is_planar lamflow::ffmpeg_runtime::av_sample_fmt_is_planar
#define av_samples_set_silence lamflow::ffmpeg_runtime::av_samples_set_silence
#define av_strerror lamflow::ffmpeg_runtime::av_strerror
#define avio_alloc_context lamflow::ffmpeg_runtime::avio_alloc_context
#define avio_context_free lamflow::ffmpeg_runtime::avio_context_free
#define avio_flush lamflow::ffmpeg_runtime::avio_flush
#define avutil_version lamflow::ffmpeg_runtime::avutil_version

#define avcodec_alloc_context3 lamflow::ffmpeg_runtime::avcodec_alloc_context3
#define avcodec_find_decoder lamflow::ffmpeg_runtime::avcodec_find_decoder
#define avcodec_find_encoder lamflow::ffmpeg_runtime::avcodec_find_encoder
#define avcodec_find_encoder_by_name lamflow::ffmpeg_runtime::avcodec_find_encoder_by_name
#define avcodec_free_context lamflow::ffmpeg_runtime::avcodec_free_context
#define avcodec_get_hw_config lamflow::ffmpeg_runtime::avcodec_get_hw_config
#define avcodec_open2 lamflow::ffmpeg_runtime::avcodec_open2
#define avcodec_parameters_copy lamflow::ffmpeg_runtime::avcodec_parameters_copy
#define avcodec_parameters_from_context lamflow::ffmpeg_runtime::avcodec_parameters_from_context
#define avcodec_parameters_to_context lamflow::ffmpeg_runtime::avcodec_parameters_to_context
#define avcodec_receive_frame lamflow::ffmpeg_runtime::avcodec_receive_frame
#define avcodec_receive_packet lamflow::ffmpeg_runtime::avcodec_receive_packet
#define avcodec_send_frame lamflow::ffmpeg_runtime::avcodec_send_frame
#define avcodec_send_packet lamflow::ffmpeg_runtime::avcodec_send_packet
#define avcodec_version lamflow::ffmpeg_runtime::avcodec_version
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
#define avcodec_get_supported_config lamflow::ffmpeg_runtime::avcodec_get_supported_config
#endif

#define av_find_best_stream lamflow::ffmpeg_runtime::av_find_best_stream
#define av_find_input_format lamflow::ffmpeg_runtime::av_find_input_format
#define av_interleaved_write_frame lamflow::ffmpeg_runtime::av_interleaved_write_frame
#define av_read_frame lamflow::ffmpeg_runtime::av_read_frame
#define av_write_trailer lamflow::ffmpeg_runtime::av_write_trailer
#define avformat_alloc_context lamflow::ffmpeg_runtime::avformat_alloc_context
#define avformat_alloc_output_context2 lamflow::ffmpeg_runtime::avformat_alloc_output_context2
#define avformat_close_input lamflow::ffmpeg_runtime::avformat_close_input
#define avformat_find_stream_info lamflow::ffmpeg_runtime::avformat_find_stream_info
#define avformat_free_context lamflow::ffmpeg_runtime::avformat_free_context
#define avformat_new_stream lamflow::ffmpeg_runtime::avformat_new_stream
#define avformat_open_input lamflow::ffmpeg_runtime::avformat_open_input
#define avformat_write_header lamflow::ffmpeg_runtime::avformat_write_header
#define avformat_version lamflow::ffmpeg_runtime::avformat_version

#define avdevice_register_all lamflow::ffmpeg_runtime::avdevice_register_all
#define avdevice_version lamflow::ffmpeg_runtime::avdevice_version

#define swr_alloc_set_opts2 lamflow::ffmpeg_runtime::swr_alloc_set_opts2
#define swr_convert lamflow::ffmpeg_runtime::swr_convert
#define swr_free lamflow::ffmpeg_runtime::swr_free
#define swr_get_delay lamflow::ffmpeg_runtime::swr_get_delay
#define swr_init lamflow::ffmpeg_runtime::swr_init
#define swresample_version lamflow::ffmpeg_runtime::swresample_version

#define sws_freeContext lamflow::ffmpeg_runtime::sws_freeContext
#define sws_getContext lamflow::ffmpeg_runtime::sws_getContext
#define sws_scale lamflow::ffmpeg_runtime::sws_scale
#define swscale_version lamflow::ffmpeg_runtime::swscale_version
#endif

#endif  // LAMFLOW_CPP_PLUGINS_FFMPEG_RUNTIME_HPP_
