#include "hisilicon_pipeline.h"

#include "ai_stream_publisher.h"
#include "encoded_stream_channel.h"
#include "time_osd.h"
#include "dev_osd.h"
#include "dev_snap.h"
#include "dev_vi_isp.h"
#include "dev_scene_iq.h"
#include "dev_selfcheck.h"
#include "dev_svp.h"
#include "aidetect/dev_aidetect.h"
#include "dev_svp_yolov8.h"
#include "font_renderer.h"
#include "media/detection.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace ipc_mini::device_adapter {
namespace {

constexpr int kDefaultIdleStopSeconds = 5;

media::Codec audio_codec_from_name(const std::string& name)
{
    if (name == "G711U") {
        return media::Codec::G711U;
    }
    if (name == "AAC") {
        return media::Codec::AAC;
    }
    return media::Codec::Unknown;
}

bool image_equal(const config::ImageConfig& a, const config::ImageConfig& b)
{
    return a.brightness == b.brightness && a.contrast == b.contrast &&
        a.saturation == b.saturation && a.sharpness == b.sharpness &&
        a.exposure_mode == b.exposure_mode &&
        a.anti_flicker == b.anti_flicker &&
        a.exposure_ms == b.exposure_ms && a.gain_db == b.gain_db;
}

/** 把图像参数下发到当前运行的 ISP（VI/ISP 未就绪时返回 false）。 */
bool apply_image_options(const std::shared_ptr<hisilicon::dev::vi>& vi,
                         const config::ImageConfig& img, int fps)
{
    auto isp = std::dynamic_pointer_cast<hisilicon::dev::vi_isp>(vi);
    if (!isp) {
        return false;
    }
    bool ok = true;
    if (!isp->apply_image_adjust(img.brightness, img.contrast,
                                 img.saturation, img.sharpness)) {
        ok = false;
    }
    if (!isp->apply_exposure_policy(img.exposure_mode, img.anti_flicker,
                                    img.exposure_ms, img.gain_db, fps)) {
        ok = false;
    }
    return ok;
}

} // namespace

HisiliconPipelineOptions hisilicon_options_from_runtime_config(
    const config::RuntimeConfig& config)
{
    HisiliconPipelineOptions device{};
    device.lane_mode = config.sensor.lane_mode;
    device.sensor_width = config.sensor.width;
    device.sensor_height = config.sensor.height;
    device.sensor_fps = config.sensor.fps;
    device.wdr_mode = config.sensor.wdr;
    device.sensor_name = config.sensor.name;
    device.streams = config.streams;
    device.audio_enabled = config.audio.enable;
    device.audio_microphone = config.audio.microphone;
    device.audio_codec = config.audio.codec;
    device.image = config.image;
    return device;
}

int HisiliconPipeline::ai_idle_stop_seconds() const
{
    const int seconds = options_.streams.ai.idle_stop_sec;
    return seconds > 0 ? seconds : kDefaultIdleStopSeconds;
}

HisiliconPipeline::HisiliconPipeline(HisiliconPipelineOptions options)
    : options_(std::move(options))
{
}

HisiliconPipeline::~HisiliconPipeline()
{
    stop();
}

device::DeviceCapabilities HisiliconPipeline::capabilities() const
{
    device::DeviceCapabilities caps;
    caps.driver = "hisilicon";
    caps.video_codecs = {"h264", "h265"};
    caps.rc_modes = {"cbr", "avbr"};
    caps.max_width = options_.sensor_width;
    caps.max_height = options_.sensor_height;
    caps.max_fps = options_.sensor_fps;
    caps.max_encode_streams = 2; /* main + sub（AI 流走独立推理通道） */
    caps.has_npu = true;         /* SVP/NPU：YOLOv8 */
    caps.has_wdr = options_.wdr_mode != 0;
    caps.has_isp_ae_control = true;
    caps.audio_codecs = {"G711U", "AAC"};
    return caps;
}

device::DeviceMetrics HisiliconPipeline::metrics() const
{
    device::DeviceMetrics m;
    auto chn = hisilicon::dev::chn::get(options_.channel_id);
    if (!chn) {
        return m;
    }
    if (auto vi = std::dynamic_pointer_cast<hisilicon::dev::vi_isp>(
            chn->video_input())) {
        isp_exposure_t expo;
        std::memset(&expo, 0, sizeof(expo));
        if (vi->get_isp_exposure_info(&expo)) {
            m.exp_time_us = static_cast<int64_t>(expo.exp_time);
            m.gain_x1024 = expo.again;
            m.iso = static_cast<int>(expo.iso);
            m.exposure_is_max = expo.is_max_exposure != 0;
        }
    }
    for (int sid = 0; sid < 2; ++sid) {
        hisilicon::dev::venc_run_stats st;
        if (!chn->query_encoder_stats(sid, &st)) {
            continue;
        }
        device::StreamMetrics sm;
        sm.stream_id = sid;
        sm.mean_qp = st.mean_qp;
        sm.discard_pics = st.discard_pics;
        sm.frame_bytes = encoded_channel_ ? encoded_channel_->last_frame_bytes(sid)
                                          : st.pic_bytes;
        sm.fps_actual = encoded_channel_ ? encoded_channel_->sample_fps(sid) : 0;
        m.streams.push_back(sm);
    }
    return m;
}

bool HisiliconPipeline::start(const std::shared_ptr<media::MediaSource>& source)
{
    if (running_ || !source) {
        return false;
    }
    source_ = source;

    /* IQ 参数目录交给设备层，VI/ISP 启动完成后会据此下发 scene_auto 参数。 */
    hisilicon::dev::scene_iq::set_dir(options_.iq_dir);

    if (!hisilicon::dev::chn::init(options_.sys_flag,
                                  static_cast<lane_divide_mode_t>(options_.lane_mode),
                                   options_.sensor_width, options_.sensor_height,
                                   options_.sensor_fps, options_.wdr_mode)) {
        return false;
    }
    sys_inited_ = true;

    const auto& streams = options_.streams;
    const bool need_osd =
        streams.main.osd.enable || streams.sub.osd.enable || streams.ai.enable;
    if (need_osd) {
        if (!options_.font_path.empty()) {
            g_freetype.set_font_path(options_.font_path.c_str());
        }
        if (!hisilicon::dev::osd::init()) {
            // Missing font must not block WebRTC; overlays stay off.
            std::fprintf(stderr,
                         "[hisi] osd/freetype init failed (font=%s) — "
                         "continue without OSD\n",
                         options_.font_path.empty()
                             ? "(default)"
                             : options_.font_path.c_str());
            options_.streams.main.osd.enable = false;
            options_.streams.sub.osd.enable = false;
            osd_inited_ = false;
        } else {
            osd_inited_ = true;
        }
    }

    encoded_channel_ = std::make_shared<EncodedStreamChannel>(
        options_.sensor_name.c_str(), streams.main.mode.c_str(),
        options_.channel_id, source);
    const media::Codec codec =
        streams.main.mode.find("H265") != std::string::npos
            ? media::Codec::H265
            : media::Codec::H264;
    if (!osd_inited_) {
        options_.streams.main.osd.enable = false;
        options_.streams.sub.osd.enable = false;
    }

    auto fail_cleanup = [this]() {
        stop_yolov8_locked();
        ai_publisher_.reset();
        hisilicon::dev::chn::enable_audio_play(false);
        hisilicon::dev::chn::enable_audio(false, false, nullptr);
        if (svp_inited_) {
            hisilicon::dev::svp::release();
            svp_inited_ = false;
        }
        if (encoded_channel_) {
            encoded_channel_->stop();
            encoded_channel_.reset();
        }
        if (osd_inited_) {
            hisilicon::dev::osd::release();
            osd_inited_ = false;
        }
        if (sys_inited_) {
            hisilicon::dev::chn::release();
            sys_inited_ = false;
        }
    };

    if (!encoded_channel_->register_encoded_tracks(streams, codec) ||
        !encoded_channel_->start_encoders(options_.streams.main,
                                          options_.streams.sub)) {
        fail_cleanup();
        return false;
    }
    /* 图像参数在 chn::start（含 IQ 加载与曝光上限）之后下发，失败不阻断出流。 */
    if (!apply_image_options(encoded_channel_->video_input(), options_.image,
                             streams.main.fps)) {
        zn_warn("[hisi] apply image params failed, keep IQ defaults");
    }

    if (streams.sub.enable &&
        streams.sub.start == config::StreamStart::Boot &&
        !encoded_channel_->set_sub_stream_enabled(true)) {
        fail_cleanup();
        return false;
    }

    if (options_.audio_enabled) {
        const media::Codec audio_codec =
            audio_codec_from_name(options_.audio_codec);
        const int sample_rate =
            audio_codec == media::Codec::AAC ? 44100 : 8000;
        const int channels =
            audio_codec == media::Codec::AAC ? 2 : 1;
        if (!encoded_channel_->register_audio_tracks(
                audio_codec, sample_rate, channels, 16) ||
            !hisilicon::dev::chn::enable_audio(
                true, options_.audio_microphone,
                options_.audio_codec.c_str())) {
            fail_cleanup();
            return false;
        }
        /*
         * Do NOT start AO/ADEC here. On inner-codec boards, enabling AO at boot
         * can starve AI capture and kill uplink audio. Speaker starts lazily on
         * first remote G711U frame (chn::play_g711u → aplay::start).
         */
        if (audio_codec == media::Codec::G711U) {
            std::fprintf(stderr,
                         "[hisi] audio capture G711U on; speaker waits for talk\n");
        }
    }

    if (streams.ai.enable) {
        if (streams.ai.acl.empty() || streams.ai.model.empty() ||
            !hisilicon::dev::svp::init(streams.ai.acl.c_str())) {
            fail_cleanup();
            return false;
        }
        svp_inited_ = true;

        ai_publisher_ = std::make_shared<AiStreamPublisher>(source);
        if (!ai_publisher_->register_track(
                streams.ai.width, streams.ai.height, streams.ai.fps)) {
            fail_cleanup();
            return false;
        }
    }

    hisilicon::dev::chn::start_capture(true);
    hisilicon::dev::chn::request_i_frame(options_.channel_id, 0);
    /* 启动自检：一行摘要记录 VI/ISP/编码/VUI/场景 IQ/音频/采集线程状态。 */
    hisilicon::dev::selfcheck::run(options_.channel_id, options_.audio_enabled);
    {
        std::lock_guard lock(stream_mutex_);
        stream_worker_stop_ = false;
        ai_worker_stop_ = false;
        sub_stream_required_ =
            streams.sub.enable &&
            streams.sub.start == config::StreamStart::Boot;
        ai_stream_required_ =
            streams.ai.enable &&
            (streams.ai.start == config::StreamStart::Boot || ai_subscribed_ ||
             ai_keep_active_);
        ++stream_generation_;
        ++ai_generation_;
        running_ = true;
    }
    stream_worker_ =
        std::thread(&HisiliconPipeline::stream_lifecycle_worker, this);
    if (streams.ai.enable) {
        ai_worker_ =
            std::thread(&HisiliconPipeline::ai_lifecycle_worker, this);
    }
    return true;
}

void HisiliconPipeline::stop()
{
    if (!running_ && !encoded_channel_ && !sys_inited_) {
        return;
    }
    {
        std::lock_guard lock(stream_mutex_);
        running_ = false;
        stream_worker_stop_ = true;
        ai_worker_stop_ = true;
        sub_stream_required_ = false;
        ai_stream_required_ = false;
        ++stream_generation_;
        ++ai_generation_;
    }
    stream_cv_.notify_all();
    ai_cv_.notify_all();
    if (stream_worker_.joinable()) {
        stream_worker_.join();
    }
    if (ai_worker_.joinable()) {
        ai_worker_.join();
    }

    {
        std::lock_guard lock(stream_mutex_);
        stop_yolov8_locked();
    }
    ai_publisher_.reset();
    {
        /* 抓拍 JPEG 通道绑在 VI/VPSS 上，释放 MPP 前必须先解绑。 */
        std::lock_guard<std::mutex> lk(snap_mutex_);
        if (snap_) {
            snap_->stop();
            snap_.reset();
        }
    }

    hisilicon::dev::chn::start_capture(false);
    hisilicon::dev::chn::enable_audio_play(false);
    hisilicon::dev::chn::enable_audio(false, false, nullptr);
    if (encoded_channel_) {
        encoded_channel_->stop();
        encoded_channel_.reset();
    }
    if (svp_inited_) {
        hisilicon::dev::svp::release();
        svp_inited_ = false;
    }
    if (osd_inited_) {
        hisilicon::dev::osd::release();
        osd_inited_ = false;
    }
    if (sys_inited_) {
        hisilicon::dev::chn::release();
        sys_inited_ = false;
    }
    std::printf("[hisi] mpp released\n");
}

bool HisiliconPipeline::request_keyframe(int channel_id, int stream_id)
{
    return hisilicon::dev::chn::request_i_frame(channel_id, stream_id);
}

bool HisiliconPipeline::set_ai_keep_active(bool active)
{
    if (!options_.streams.ai.enable) {
        return false;
    }
    std::lock_guard lock(stream_mutex_);
    if (!running_ || !encoded_channel_ || !ai_publisher_) {
        return false;
    }
    if (ai_keep_active_ == active) {
        return true;
    }
    ai_keep_active_ = active;
    ai_stream_required_ = ai_subscribed_ || ai_keep_active_;
    ++ai_generation_;
    ai_cv_.notify_all();
    zn_info("[pipeline] ai keep-active=%d required=%d", active ? 1 : 0,
            ai_stream_required_ ? 1 : 0);
    return true;
}

bool HisiliconPipeline::play_g711u(const uint8_t* data, size_t len)
{
    return hisilicon::dev::chn::play_g711u(data, len);
}

void HisiliconPipeline::set_detection_source(
    std::shared_ptr<media::DetectionSource> source)
{
    std::lock_guard lock(stream_mutex_);
    detection_source_ = std::move(source);
}

bool HisiliconPipeline::set_stream_active(
    int channel_id, int stream_id, bool active)
{
    if (channel_id != options_.channel_id) {
        return false;
    }
    if (stream_id == 0) {
        return true;
    }
    if (stream_id == AI_STREAM_ID) {
        if (!options_.streams.ai.enable) {
            return false;
        }
        std::lock_guard lock(stream_mutex_);
        if (!running_ || !encoded_channel_ || !ai_publisher_) {
            return false;
        }
        /*
         * Do NOT load/start YOLO here. subscribe(2) runs on the WebRTC
         * connected path; model load would block video uplink for seconds.
         * ai_lifecycle_worker starts/stops YOLO asynchronously.
         */
        ai_subscribed_ = active;
        ai_stream_required_ = ai_subscribed_ || ai_keep_active_;
        ++ai_generation_;
        ai_cv_.notify_all();
        return true;
    }
    if (stream_id != SUB_STREAM_ID || !options_.streams.sub.enable) {
        return false;
    }

    std::lock_guard lock(stream_mutex_);
    if (!running_ || !encoded_channel_) {
        return false;
    }
    sub_stream_required_ = active;
    ++stream_generation_;
    stream_cv_.notify_all();
    if (!active) {
        return true;
    }
    if (encoded_channel_->set_sub_stream_enabled(true)) {
        return true;
    }
    sub_stream_required_ = false;
    ++stream_generation_;
    stream_cv_.notify_all();
    return false;
}

void HisiliconPipeline::stream_lifecycle_worker()
{
    std::unique_lock lock(stream_mutex_);
    while (!stream_worker_stop_) {
        stream_cv_.wait(lock, [this] {
            return stream_worker_stop_ || !sub_stream_required_;
        });
        if (stream_worker_stop_) {
            break;
        }
        const uint64_t generation = stream_generation_;
        const bool changed = stream_cv_.wait_for(
            lock, std::chrono::seconds(ai_idle_stop_seconds()),
            [this, generation] {
                return stream_worker_stop_ || sub_stream_required_ ||
                    stream_generation_ != generation;
            });
        if (changed || stream_worker_stop_ || sub_stream_required_) {
            continue;
        }
        if (encoded_channel_) {
            encoded_channel_->set_sub_stream_enabled(false);
        }
        stream_cv_.wait(lock, [this] {
            return stream_worker_stop_ || sub_stream_required_;
        });
    }
}

void HisiliconPipeline::ai_lifecycle_worker()
{
    std::unique_lock lock(stream_mutex_);
    while (!ai_worker_stop_) {
        ai_cv_.wait(lock, [this] {
            return ai_worker_stop_ ||
                (ai_stream_required_ && !yolov8_) ||
                (!ai_stream_required_ && static_cast<bool>(yolov8_));
        });
        if (ai_worker_stop_) {
            break;
        }

        if (ai_stream_required_ && !yolov8_) {
            const uint64_t generation = ai_generation_;
            std::printf("[ipc_mini] yolov8 starting in background...\n");
            std::fflush(stdout);
            lock.unlock();
            const bool ok = start_yolov8_async(generation);
            lock.lock();
            if (ok) {
                std::printf("[ipc_mini] yolov8 ready\n");
                std::fflush(stdout);
            } else if (ai_stream_required_ && ai_generation_ == generation &&
                       !yolov8_) {
                std::fprintf(stderr,
                             "[ipc_mini] yolov8 start failed; preview keeps "
                             "running without detections\n");
                ai_stream_required_ = false;
                ++ai_generation_;
            }
            continue;
        }

        if (!ai_stream_required_ && yolov8_) {
            const uint64_t generation = ai_generation_;
            const bool changed = ai_cv_.wait_for(
                lock, std::chrono::seconds(ai_idle_stop_seconds()),
                [this, generation] {
                    return ai_worker_stop_ || ai_stream_required_ ||
                        ai_generation_ != generation;
                });
            if (changed || ai_worker_stop_ || ai_stream_required_) {
                continue;
            }
            stop_yolov8_locked();
        }
    }
}

bool HisiliconPipeline::start_yolov8_async(uint64_t generation)
{
    std::shared_ptr<EncodedStreamChannel> channel;
    std::shared_ptr<AiStreamPublisher> publisher;
    std::shared_ptr<media::DetectionSource> source;
    std::string model_file;
    std::string engine = "yolov8";
    int channel_id = 0;
    int ai_width = 640;
    int ai_height = 640;
    int ai_fps = 1;
    {
        std::lock_guard lock(stream_mutex_);
        if (ai_worker_stop_ || !ai_stream_required_ ||
            ai_generation_ != generation || yolov8_ || !encoded_channel_ ||
            !ai_publisher_ || !svp_inited_) {
            return false;
        }
        channel = encoded_channel_;
        publisher = ai_publisher_;
        source = detection_source_;
        model_file = options_.streams.ai.model;
        engine = options_.streams.ai.engine;
        channel_id = options_.channel_id;
        ai_width = options_.streams.ai.width;
        ai_height = options_.streams.ai.height;
        ai_fps = options_.streams.ai.fps;
    }

    auto vi = channel->video_input();
    if (!vi) {
        return false;
    }

    std::shared_ptr<hisilicon::dev::svp_detector> detector;
    if (engine == "aidetect") {
        std::vector<std::string> models;
        size_t pos = 0;
        while (pos <= model_file.size()) {
            const size_t comma = model_file.find(',', pos);
            const std::string part = model_file.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!part.empty()) {
                models.push_back(part);
            }
            if (comma == std::string::npos) {
                break;
            }
            pos = comma + 1;
        }
        detector = std::make_shared<hisilicon::dev::aidetect>(
            channel_id, AI_STREAM_ID, vi, models);
    } else {
        detector = std::make_shared<hisilicon::dev::yolov8>(
            channel_id, AI_STREAM_ID, vi, model_file.c_str());
    }
    if (source) {
        detector->set_detection_hook(
            [source, ai_width, ai_height](
                const hisilicon::dev::svp_npu_rect_info_t& info) {
                media::DetectionResult result;
                /* 事件时间戳统一用 UTC 毫秒（与录像对象/事件库同一时间轴）。 */
                result.pts_ms = static_cast<int64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count());
                const int fw = info.frame_width > 0
                                   ? static_cast<int>(info.frame_width) : ai_width;
                const int fh = info.frame_height > 0
                                   ? static_cast<int>(info.frame_height) : ai_height;
                result.frame_width = fw;
                result.frame_height = fh;
                const float norm_w = fw > 0 ? static_cast<float>(fw) : 640.f;
                const float norm_h = fh > 0 ? static_cast<float>(fh) : 640.f;
                const td_u16 n =
                    std::min<td_u16>(info.num, SVP_RECT_NUM);
                result.boxes.reserve(n);
                for (td_u16 i = 0; i < n; ++i) {
                    const auto& r = info.rect[i];
                    media::DetectionBox box;
                    box.class_id = r.class_id;
                    box.score = r.score;
                    box.label = r.label;
                    const float x0 = static_cast<float>(r.point[0].x);
                    const float y0 = static_cast<float>(r.point[0].y);
                    const float x1 = static_cast<float>(r.point[2].x);
                    const float y1 = static_cast<float>(r.point[2].y);
                    box.x = x0 / norm_w;
                    box.y = y0 / norm_h;
                    box.w = (x1 - x0) / norm_w;
                    box.h = (y1 - y0) / norm_h;
                    result.boxes.push_back(box);
                }
                source->publish(std::move(result));
            });
    }

    /* Model load + VPSS/NPU setup — may take seconds; mutex not held. */
    if (!detector->start(channel->svc_venc_chn())) {
        return false;
    }

    const int width = detector->venc_w();
    const int height = detector->venc_h();
    {
        std::lock_guard lock(stream_mutex_);
        if (ai_worker_stop_ || !ai_stream_required_ ||
            ai_generation_ != generation || yolov8_) {
            detector->stop();
            return false;
        }
        if (width > 0 && height > 0) {
            publisher->register_track(width, height, ai_fps);
        }
        detector->register_stream_observer(publisher);
        yolov8_ = std::move(detector);
    }
    return true;
}

void HisiliconPipeline::stop_yolov8_locked()
{
    if (!yolov8_) {
        return;
    }
    if (ai_publisher_) {
        yolov8_->unregister_stream_observer(ai_publisher_);
    }
    yolov8_->stop();
    yolov8_.reset();
}

int HisiliconPipeline::get_encoder_params(int channel_id, int stream_id,
                                           device::EncoderParams* out) const
{
    if (!out || channel_id != options_.channel_id) {
        return -1;
    }
    const config::EncodedStreamConfig* sc = nullptr;
    if (stream_id == 0) {
        sc = &options_.streams.main;
    } else if (stream_id == 1) {
        sc = &options_.streams.sub;
    }
    if (!sc) {
        return -1;
    }
    out->codec = sc->mode.find("H265") != std::string::npos ? "H265" : "H264";
    out->width = sc->width;
    out->height = sc->height;
    out->fps = sc->fps;
    out->bitrate_kbps = sc->bitrate_kbps;
    out->rc_mode = sc->rc_mode;
    out->gov_length = 0; /* 当前编码通道未上报 GOP 长度 */
    return 0;
}

int HisiliconPipeline::set_encoder_params(int channel_id, int stream_id,
                                          const device::EncoderParams& update,
                                          std::string* error)
{
    if (channel_id != options_.channel_id) {
        return -1;
    }
    config::EncodedStreamConfig* sc = nullptr;
    if (stream_id == 0) {
        sc = &options_.streams.main;
    } else if (stream_id == 1) {
        sc = &options_.streams.sub;
    }
    if (!sc) {
        return -1;
    }
    const std::string cur_codec =
        sc->mode.find("H265") != std::string::npos ? "H265" : "H264";
    /* 编码族/分辨率变更要重建编码通道，不能在线上热切。 */
    if (!update.codec.empty() && update.codec != cur_codec) {
        if (error) {
            *error = "codec change requires stream restart";
        }
        return -2;
    }
    if ((update.width > 0 && update.width != sc->width) ||
        (update.height > 0 && update.height != sc->height)) {
        if (error) {
            *error = "resolution change requires stream restart";
        }
        return -2;
    }
    const int new_fps = update.fps > 0 ? update.fps : sc->fps;
    const int new_br = update.bitrate_kbps > 0 ? update.bitrate_kbps : sc->bitrate_kbps;
    if (new_fps != sc->fps || new_br != sc->bitrate_kbps) {
        if (!encoded_channel_ ||
            !encoded_channel_->set_encoder_rc(stream_id, new_br, new_fps)) {
            if (error) {
                *error = "set_encoder_rc failed";
            }
            return -1;
        }
        sc->fps = new_fps;
        sc->bitrate_kbps = new_br;
        zn_info("[device] encoder stream=%d fps=%d bitrate=%d kbps (protocol set)", stream_id,
                new_fps, new_br);
    }
    /* gov_length 目前不支持在线修改，忽略并保持成功。 */
    return 0;
}

bool HisiliconPipeline::snapshot_jpeg(int channel_id, int stream_id,
                                      std::vector<uint8_t>* out)
{
    (void)stream_id; /* JPEG 通道绑在 VI 的 VPSS 输出上，与码流无关 */
    if (!out) {
        return false;
    }
    std::lock_guard<std::mutex> lk(snap_mutex_);
    auto chn = hisilicon::dev::chn::get(channel_id);
    if (!chn) {
        return false;
    }
    if (!snap_) {
        auto vi = chn->video_input();
        if (!vi) {
            return false;
        }
        auto created = std::make_shared<hisilicon::dev::snap>(vi);
        if (!created->start()) {
            return false;
        }
        snap_ = created;
    }
    return snap_->trigger_buf(*out, 80, nullptr);
}

core::DeviceApplyResult HisiliconPipeline::apply_config(
    const config::RuntimeConfig& config)
{
    core::DeviceApplyResult result;
    std::lock_guard<std::mutex> apply_lock(apply_mutex_);

    HisiliconPipelineOptions next =
        hisilicon_options_from_runtime_config(config);
    next.channel_id = options_.channel_id;
    next.sys_flag = options_.sys_flag;
    next.font_path = options_.font_path;
    next.iq_dir = options_.iq_dir;

    const HisiliconPipelineOptions& cur = options_;
    const config::StreamsConfig& cs = cur.streams;
    const config::StreamsConfig& ns = next.streams;

    /* ---- 1. 需重启进程：VI/传感器初始化参数（保持旧值，不改写 options_） ---- */
    auto need_restart = [&result](const char* name) {
        result.need_restart.push_back(name);
    };
    if (cur.sensor_name != next.sensor_name) need_restart("sensor.name");
    if (cur.lane_mode != next.lane_mode) need_restart("sensor.lane_mode");
    if (cur.sensor_width != next.sensor_width) need_restart("sensor.width");
    if (cur.sensor_height != next.sensor_height) need_restart("sensor.height");
    if (cur.sensor_fps != next.sensor_fps) need_restart("sensor.fps");
    if (cur.wdr_mode != next.wdr_mode) need_restart("sensor.wdr");
    next.sensor_name = cur.sensor_name;
    next.lane_mode = cur.lane_mode;
    next.sensor_width = cur.sensor_width;
    next.sensor_height = cur.sensor_height;
    next.sensor_fps = cur.sensor_fps;
    next.wdr_mode = cur.wdr_mode;

    /* main 码流关闭无法热切换（管线以主码流为根），要求重启。 */
    if (cs.main.enable != ns.main.enable) {
        need_restart("streams.main.enable");
        next.streams.main.enable = cs.main.enable;
    }

    /* ---- 2. 需进程内重启编码管线：编码器结构参数 ---- */
    std::vector<std::string> restart_fields;
    auto stream_restart = [&restart_fields](bool changed, const char* name) {
        if (changed) {
            restart_fields.push_back(name);
        }
    };
    stream_restart(cs.main.start != ns.main.start, "streams.main.start");
    stream_restart(cs.main.mode != ns.main.mode, "streams.main.encoder.mode");
    stream_restart(cs.main.width != ns.main.width, "streams.main.encoder.width");
    stream_restart(cs.main.height != ns.main.height, "streams.main.encoder.height");
    stream_restart(cs.main.svc != ns.main.svc, "streams.main.encoder.svc");
    stream_restart(cs.sub.enable != ns.sub.enable, "streams.sub.enable");
    stream_restart(cs.sub.start != ns.sub.start, "streams.sub.start");
    stream_restart(cs.sub.mode != ns.sub.mode, "streams.sub.encoder.mode");
    stream_restart(cs.sub.width != ns.sub.width, "streams.sub.encoder.width");
    stream_restart(cs.sub.height != ns.sub.height, "streams.sub.encoder.height");
    stream_restart(cs.sub.svc != ns.sub.svc, "streams.sub.encoder.svc");
    stream_restart(cs.ai.enable != ns.ai.enable, "streams.ai.enable");
    stream_restart(cs.ai.start != ns.ai.start, "streams.ai.start");
    stream_restart(cs.ai.engine != ns.ai.engine, "streams.ai.engine");
    stream_restart(cs.ai.model != ns.ai.model, "streams.ai.model");
    stream_restart(cs.ai.acl != ns.ai.acl, "streams.ai.acl");
    stream_restart(cs.ai.width != ns.ai.width, "streams.ai.width");
    stream_restart(cs.ai.height != ns.ai.height, "streams.ai.height");
    stream_restart(cs.ai.fps != ns.ai.fps, "streams.ai.fps");
    stream_restart(cs.ai.idle_stop_sec != ns.ai.idle_stop_sec,
                   "streams.ai.idle_stop_sec");

    /* ---- 3. 可在线生效：码率/帧率/OSD/音频 ---- */
    const bool main_bitrate = cs.main.bitrate_kbps != ns.main.bitrate_kbps;
    const bool main_fps = cs.main.fps != ns.main.fps;
    const bool main_osd = !time_osd_equal(cs.main.osd, ns.main.osd);
    const bool sub_bitrate = cs.sub.bitrate_kbps != ns.sub.bitrate_kbps;
    const bool sub_fps = cs.sub.fps != ns.sub.fps;
    const bool sub_osd = !time_osd_equal(cs.sub.osd, ns.sub.osd);
    const bool audio_changed = cur.audio_enabled != next.audio_enabled ||
        cur.audio_codec != next.audio_codec ||
        cur.audio_microphone != next.audio_microphone;
    const bool image_changed = !image_equal(cur.image, next.image);
    auto push_image_names = [&](std::vector<std::string>& out) {
        if (cur.image.brightness != next.image.brightness) out.push_back("image.brightness");
        if (cur.image.contrast != next.image.contrast) out.push_back("image.contrast");
        if (cur.image.saturation != next.image.saturation) out.push_back("image.saturation");
        if (cur.image.sharpness != next.image.sharpness) out.push_back("image.sharpness");
        if (cur.image.exposure_mode != next.image.exposure_mode)
            out.push_back("image.exposure_mode");
        if (cur.image.anti_flicker != next.image.anti_flicker)
            out.push_back("image.anti_flicker");
        if (cur.image.exposure_ms != next.image.exposure_ms)
            out.push_back("image.exposure_ms");
        if (cur.image.gain_db != next.image.gain_db) out.push_back("image.gain_db");
    };

    auto record_live_names = [&result, &main_bitrate, &main_fps, &main_osd,
                              &sub_bitrate, &sub_fps, &sub_osd]() {
        if (main_bitrate) result.applied.push_back("streams.main.encoder.bitrate_kbps");
        if (main_fps) result.applied.push_back("streams.main.encoder.fps");
        if (main_osd) result.applied.push_back("streams.main.osd");
        if (sub_bitrate) result.applied.push_back("streams.sub.encoder.bitrate_kbps");
        if (sub_fps) result.applied.push_back("streams.sub.encoder.fps");
        if (sub_osd) result.applied.push_back("streams.sub.osd");
    };

    if (!running_ || !encoded_channel_) {
        /* 未运行：记录配置，下次 start 时生效。 */
        options_ = next;
        result.applied.insert(result.applied.end(),
                              restart_fields.begin(), restart_fields.end());
        record_live_names();
        if (audio_changed) {
            result.applied.push_back("audio");
        }
        if (image_changed) {
            push_image_names(result.applied);
        }
        return result;
    }

    if (!restart_fields.empty()) {
        /* 编码器结构参数（分辨率/编码模式/开关/AI 管线）变更：不在进程内
         * 释放再重建 MPP 管线（HiSilicon 侧释放/重入不可靠，失败会留下
         * VI/VPSS/VENC 无帧状态）。保持当前 options_ 不变，提示重启进程后
         * 由配置重新初始化生效；同批的在线参数也一并提示重启。 */
        for (const auto& f : restart_fields) {
            result.need_restart.push_back(f);
        }
        if (main_bitrate) result.need_restart.push_back("streams.main.encoder.bitrate_kbps");
        if (main_fps) result.need_restart.push_back("streams.main.encoder.fps");
        if (main_osd) result.need_restart.push_back("streams.main.osd");
        if (sub_bitrate) result.need_restart.push_back("streams.sub.encoder.bitrate_kbps");
        if (sub_fps) result.need_restart.push_back("streams.sub.encoder.fps");
        if (sub_osd) result.need_restart.push_back("streams.sub.osd");
        if (cur.audio_enabled != next.audio_enabled) result.need_restart.push_back("audio.enable");
        if (cur.audio_microphone != next.audio_microphone)
            result.need_restart.push_back("audio.microphone");
        if (cur.audio_codec != next.audio_codec) result.need_restart.push_back("audio.codec");
        if (image_changed) push_image_names(result.need_restart);
        return result;
    }

    /* 仅在线参数变更：逐项下发，失败的字段回退并标记 need_restart。 */
    auto revert_main = [&]() {
        next.streams.main.bitrate_kbps = cs.main.bitrate_kbps;
        next.streams.main.fps = cs.main.fps;
        next.streams.main.osd = cs.main.osd;
    };
    auto revert_sub = [&]() {
        next.streams.sub.bitrate_kbps = cs.sub.bitrate_kbps;
        next.streams.sub.fps = cs.sub.fps;
        next.streams.sub.osd = cs.sub.osd;
    };

    if (main_bitrate || main_fps) {
        if (encoded_channel_->set_encoder_rc(
                MAIN_STREAM_ID, ns.main.bitrate_kbps, ns.main.fps)) {
            if (main_bitrate) result.applied.push_back("streams.main.encoder.bitrate_kbps");
            if (main_fps) result.applied.push_back("streams.main.encoder.fps");
        } else {
            result.ok = false;
            need_restart("streams.main.encoder");
            revert_main();
        }
    }
    if (main_osd) {
        if (encoded_channel_->set_time_osd(MAIN_STREAM_ID,
                                           make_time_osd(ns.main.osd))) {
            result.applied.push_back("streams.main.osd");
        } else {
            result.ok = false;
            need_restart("streams.main.osd");
            revert_main();
        }
    }
    if (sub_bitrate || sub_fps) {
        if (encoded_channel_->set_encoder_rc(
                SUB_STREAM_ID, ns.sub.bitrate_kbps, ns.sub.fps)) {
            if (sub_bitrate) result.applied.push_back("streams.sub.encoder.bitrate_kbps");
            if (sub_fps) result.applied.push_back("streams.sub.encoder.fps");
        } else {
            result.ok = false;
            need_restart("streams.sub.encoder");
            revert_sub();
        }
    }
    if (sub_osd) {
        if (encoded_channel_->set_time_osd(SUB_STREAM_ID,
                                           make_time_osd(ns.sub.osd))) {
            result.applied.push_back("streams.sub.osd");
        } else {
            result.ok = false;
            need_restart("streams.sub.osd");
            revert_sub();
        }
    }

    /* 音频开关 / 编码变更：WMIP/WebRTC 会话的音频编码在 SDP 协商时固定，热改会让
     * 已建立的推流缺少/错配音轨，因此统一提示重启进程，由重启后重新初始化。 */
    if (audio_changed) {
        if (cur.audio_enabled != next.audio_enabled) result.need_restart.push_back("audio.enable");
        if (cur.audio_microphone != next.audio_microphone)
            result.need_restart.push_back("audio.microphone");
        if (cur.audio_codec != next.audio_codec) result.need_restart.push_back("audio.codec");
        next.audio_enabled = cur.audio_enabled;
        next.audio_microphone = cur.audio_microphone;
        next.audio_codec = cur.audio_codec;
    }

    if (image_changed) {
        if (encoded_channel_ &&
            apply_image_options(encoded_channel_->video_input(), next.image,
                                ns.main.fps)) {
            push_image_names(result.applied);
        } else {
            result.ok = false;
            need_restart("image");
            next.image = cur.image;
        }
    }

    options_ = next;
    return result;
}

} // namespace ipc_mini::device_adapter
