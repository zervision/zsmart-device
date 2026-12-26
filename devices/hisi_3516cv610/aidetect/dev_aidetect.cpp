#include "dev_sys.h"
#include "dev_aidetect.h"
#include "dev_log.h"
#include <util/check_interval.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace hisilicon{namespace dev{
namespace {

const char* aidetect_class_name(td_u32 class_type)
{
    switch (class_type) {
    case OT_AIDETECT_CLASS_FACE: return "face";
    case OT_AIDETECT_CLASS_HUMAN: return "human";
    case OT_AIDETECT_CLASS_VEHICLE: return "vehicle";
    case OT_AIDETECT_CLASS_PET: return "pet";
    case OT_AIDETECT_CLASS_GARBAGE: return "garbage";
    case OT_AIDETECT_CLASS_BAG: return "bag";
    case OT_AIDETECT_CLASS_WALLET: return "wallet";
    case OT_AIDETECT_CLASS_PHONE: return "phone";
    case OT_AIDETECT_CLASS_HEAD_SHOULDER: return "head_shoulder";
    case OT_AIDETECT_CLASS_BICYCLE: return "bicycle";
    case OT_AIDETECT_CLASS_MOTORCYCLE: return "motorcycle";
    case OT_AIDETECT_CLASS_PACKAGE: return "package";
    default: return "unknown";
    }
}

/* 映射到既有 COCO 类别号（事件规则 / 云端叠加按此约定）。 */
bool map_aidetect_class(td_u32 class_type, td_u16* out_id, const char** out_label)
{
    switch (class_type) {
    case OT_AIDETECT_CLASS_HUMAN:
        *out_id = 0; *out_label = "person"; return true;
    case OT_AIDETECT_CLASS_VEHICLE:
        *out_id = 2; *out_label = "vehicle"; return true;
    case OT_AIDETECT_CLASS_PET:
        *out_id = 15; *out_label = "pet"; return true;
    case OT_AIDETECT_CLASS_BICYCLE:
        *out_id = 1; *out_label = "bicycle"; return true;
    case OT_AIDETECT_CLASS_MOTORCYCLE:
        *out_id = 3; *out_label = "motorcycle"; return true;
    default:
        return false;
    }
}

/* 一帧最多合并的检测框数（每个模型对象上限 20，跨类累加，截断到 SVP_RECT_NUM）。 */
constexpr td_u32 kMaxObjectsPerClass = 20;
constexpr td_u32 kVpssDetectFps = 5;
constexpr td_u32 kVpssSrcFps = 30;

} // namespace

    aidetect::aidetect(int32_t chn,int32_t stream,std::shared_ptr<vi> vi_ptr,
                       const std::vector<std::string>& model_paths)
        :svp_detector("aidetect_stream",chn,stream),m_vi_ptr(vi_ptr)
    {
        m_models.resize(model_paths.size());
        for (size_t i = 0; i < model_paths.size(); ++i) {
            m_models[i].path = model_paths[i];
        }
        m_vpss_grp = 0;

        memset(&m_venc_chn_attr,0,sizeof(m_venc_chn_attr));
        m_venc_chn_attr.venc_attr.type = OT_PT_H264;
        m_venc_chn_attr.venc_attr.is_by_frame = TD_TRUE;
        m_venc_chn_attr.venc_attr.profile = 0;
        m_venc_chn_attr.venc_attr.h264_attr.rcn_ref_share_buf_en = TD_TRUE;
        m_venc_chn_attr.venc_attr.h264_attr.frame_buf_ratio = 75;
        m_venc_chn_attr.gop_attr.gop_mode = OT_VENC_GOP_MODE_NORMAL_P;
        m_venc_chn_attr.gop_attr.normal_p.ip_qp_delta = 2;
        m_venc_chn_attr.rc_attr.rc_mode = OT_VENC_RC_MODE_H264_CBR;
        m_venc_chn_attr.rc_attr.h264_cbr.gop = (td_u32)(kVpssDetectFps * 2);
        m_venc_chn_attr.rc_attr.h264_cbr.stats_time = 1;
        m_venc_chn_attr.rc_attr.h264_cbr.src_frame_rate = kVpssDetectFps;
        m_venc_chn_attr.rc_attr.h264_cbr.dst_frame_rate = kVpssDetectFps;
        m_venc_chn_attr.rc_attr.h264_cbr.bit_rate = 1000;

        m_venc_chn = sys::alloc_venc_chn();
    }

    aidetect::~aidetect()
    {
        stop();
        if(m_venc_chn >= 0)
        {
            sys::free_venc_chn(m_venc_chn);
            m_venc_chn = -1;
        }
    }

    int32_t aidetect::venc_w()
    {
        return (int32_t)m_venc_chn_attr.venc_attr.pic_width;
    }

    int32_t aidetect::venc_h()
    {
        return (int32_t)m_venc_chn_attr.venc_attr.pic_height;
    }

    void aidetect::set_detection_hook(
        std::function<void(const svp_npu_rect_info_t&)> hook)
    {
        m_detection_hook = std::move(hook);
    }

    bool aidetect::create_vb_pool(ModelCtx& m)
    {
        ot_vb_pool_cfg vb_pool_cfg = { 0 };
        ot_pic_buf_attr pic_buf_attr = { 0 };
        td_u64 blk_size = 0;

        pic_buf_attr.width = m.vpss_attr.width;
        pic_buf_attr.height = m.vpss_attr.height;
        pic_buf_attr.compress_mode = OT_COMPRESS_MODE_NONE;
        pic_buf_attr.align = OT_DEFAULT_ALIGN;
        pic_buf_attr.bit_width = OT_DATA_BIT_WIDTH_8;
        pic_buf_attr.pixel_format = OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420;
        pic_buf_attr.video_format = OT_VIDEO_FORMAT_LINEAR;
        blk_size = ot_common_get_pic_buf_size(&pic_buf_attr);
        vb_pool_cfg.blk_size = blk_size;
        vb_pool_cfg.blk_cnt = 4;
        m.pool = ss_mpi_vb_create_pool(&vb_pool_cfg);
        if(m.pool == OT_VB_INVALID_POOL_ID)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_vb_create_pool failed");
            return false;
        }
        return true;
    }

    void aidetect::destroy_vb_pool(ModelCtx& m)
    {
        if(m.pool != OT_VB_INVALID_POOL_ID)
        {
            ss_mpi_vb_destroy_pool(m.pool);
            m.pool = OT_VB_INVALID_POOL_ID;
        }
    }

    bool aidetect::start_model(ModelCtx& m, size_t index)
    {
        td_s32 ret;

        if(index >= OT_AIDETECT_MAX_CHN_NUM)
        {
            DEV_WRITE_LOG_ERROR("too many aidetect models (%zu)", m_models.size());
            return false;
        }
        if(m.path.empty())
        {
            DEV_WRITE_LOG_ERROR("aidetect model path empty");
            return false;
        }

        ot_aidetect_input_model input_model;
        memset(&input_model, 0, sizeof(input_model));
        input_model.model_load_mode = OT_AIDETECT_MODEL_LOAD_FROM_PATH;
        input_model.model = (td_void*)m.path.c_str();
        input_model.size = (td_u32)m.path.size();

        ot_aidetect_chn_attr chn_attr;
        memset(&chn_attr, 0, sizeof(chn_attr));
        m.chn = (ot_aidetect_chn)index;
        ret = ss_mpi_aidetect_create_chn(m.chn, &input_model, &chn_attr);
        if(ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_aidetect_create_chn[%d] failed %s: %#x", m.chn, m.path.c_str(), ret);
            return false;
        }
        m.chn_created = true;

        memset(&m.info, 0, sizeof(m.info));
        ret = ss_mpi_aidetect_get_model_info(m.chn, &m.info);
        if(ret != TD_SUCCESS || m.info.size.width == 0 || m.info.size.height == 0)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_aidetect_get_model_info failed %s: %#x", m.path.c_str(), ret);
            stop_model(m);
            return false;
        }
        DEV_WRITE_LOG_INFO("aidetect[%d] model=%s input=%ux%u class_num=%u", (int)index,
                           m.path.c_str(), m.info.size.width, m.info.size.height, m.info.class_num);
        for(td_u32 i = 0; i < m.info.class_num && i < (td_u32)OT_AIDETECT_CLASS_BUTT; ++i)
        {
            DEV_WRITE_LOG_INFO("aidetect[%d] class[%u]=%s(%d)", (int)index, i,
                               aidetect_class_name((td_u32)m.info.classes[i]),
                               (int)m.info.classes[i]);
        }

        /* 与 SDK sample 一致：读出默认通道参数，开启内置跟踪（track_id 稳定），
         * 阈值沿用 SDK 默认值并打印，便于现场确认。 */
        ot_aidetect_chn_attr track_attr;
        memset(&track_attr, 0, sizeof(track_attr));
        if(ss_mpi_aidetect_get_chn_attr(m.chn, &track_attr) == TD_SUCCESS)
        {
            track_attr.track_class_num = 0;
            for(td_u32 i = 0; i < m.info.class_num && i < (td_u32)OT_AIDETECT_CLASS_BUTT; ++i)
            {
                const td_u32 t = track_attr.track_class_num;
                track_attr.track_class_attr[t].class_type = m.info.classes[i];
                track_attr.track_class_attr[t].track_en = TD_TRUE;
                track_attr.track_class_num = t + 1;
            }
            if(ss_mpi_aidetect_set_chn_attr(m.chn, &track_attr) != TD_SUCCESS)
            {
                DEV_WRITE_LOG_WARN("aidetect[%d] set tracking attr failed", (int)index);
            }
        }
        /* 阈值/跟踪保持：降低阈值提升召回，track_miss_frame_num 让目标短暂漏检时
         * 框不立即消失（5fps 下 15 帧≈3 秒），解决框闪烁问题。 */
        ot_aidetect_chn_param chn_param;
        memset(&chn_param, 0, sizeof(chn_param));
        if(ss_mpi_aidetect_get_chn_param(m.chn, &chn_param) == TD_SUCCESS)
        {
            constexpr td_float kDetectThreshold = 0.30f;
            constexpr td_u32 kTrackMissFrames = 15;
            for(td_u32 i = 0; i < chn_param.detect_threshold_num; ++i)
            {
                DEV_WRITE_LOG_INFO("aidetect[%d] threshold class=%d default=%.2f", (int)index,
                                   (int)chn_param.detect_threshold[i].class_type,
                                   chn_param.detect_threshold[i].detect_threshold);
                chn_param.detect_threshold[i].detect_threshold = kDetectThreshold;
                chn_param.detect_threshold[i].track_miss_frame_num = kTrackMissFrames;
            }
            if(ss_mpi_aidetect_set_chn_param(m.chn, &chn_param) != TD_SUCCESS)
            {
                DEV_WRITE_LOG_WARN("aidetect[%d] set chn param failed", (int)index);
            }
        }

        init_result(m);

        memset(&m.vpss_attr, 0, sizeof(m.vpss_attr));
        m.vpss_attr.mirror_en = TD_FALSE;
        m.vpss_attr.flip_en = TD_FALSE;
        m.vpss_attr.border_en = TD_FALSE;
        m.vpss_attr.width = m.info.size.width;
        m.vpss_attr.height = m.info.size.height;
        m.vpss_attr.depth = 1;
        m.vpss_attr.chn_mode = OT_VPSS_CHN_MODE_USER;
        m.vpss_attr.video_format = OT_VIDEO_FORMAT_LINEAR;
        m.vpss_attr.dynamic_range = OT_DYNAMIC_RANGE_SDR8;
        m.vpss_attr.pixel_format = OT_PIXEL_FORMAT_YVU_SEMIPLANAR_420;
        m.vpss_attr.compress_mode = OT_COMPRESS_MODE_NONE;
        m.vpss_attr.aspect_ratio.mode = OT_ASPECT_RATIO_NONE;
        m.vpss_attr.frame_rate.src_frame_rate = kVpssSrcFps;
        m.vpss_attr.frame_rate.dst_frame_rate = kVpssDetectFps;

        m.vpss_chn = (ot_vpss_chn)(1 + index);

        if(!create_vb_pool(m))
        {
            stop_model(m);
            return false;
        }
        ret = ss_mpi_vpss_set_chn_vb_src(m_vpss_grp, m.vpss_chn, OT_VB_SRC_USER);
        if(ret != TD_SUCCESS ||
           (ret = ss_mpi_vpss_attach_chn_vb_pool(m_vpss_grp, m.vpss_chn, m.pool)) != TD_SUCCESS ||
           (ret = ss_mpi_vpss_set_chn_attr(m_vpss_grp, m.vpss_chn, &m.vpss_attr)) != TD_SUCCESS ||
           (ret = ss_mpi_vpss_enable_chn(m_vpss_grp, m.vpss_chn)) != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("aidetect[%d] vpss chn%d setup failed with %#x", (int)index,
                                (int)m.vpss_chn, ret);
            stop_model(m);
            return false;
        }
        m.vpss_created = true;
        return true;
    }

    void aidetect::stop_model(ModelCtx& m)
    {
        if(m.vpss_created)
        {
            ss_mpi_vpss_disable_chn(m_vpss_grp, m.vpss_chn);
            m.vpss_created = false;
        }
        destroy_vb_pool(m);
        free_result(m);
        if(m.chn_created)
        {
            ss_mpi_aidetect_destroy_chn(m.chn);
            m.chn_created = false;
        }
    }

    void aidetect::init_result(ModelCtx& m)
    {
        memset(&m.result, 0, sizeof(m.result));
        const td_u32 class_num = std::min<td_u32>((td_u32)m.info.class_num, (td_u32)OT_AIDETECT_CLASS_BUTT);
        m.result.class_num = class_num;
        for(td_u32 i = 0; i < class_num; ++i)
        {
            m.result.object_class[i].class_type = m.info.classes[i];
            m.result.object_class[i].object_capacity = kMaxObjectsPerClass;
            m.result.object_class[i].objects = (ot_aidetect_object*)malloc(
                sizeof(ot_aidetect_object) * kMaxObjectsPerClass);
            if(m.result.object_class[i].objects == TD_NULL)
            {
                m.result.object_class[i].object_capacity = 0;
                continue;
            }
            memset(m.result.object_class[i].objects, 0,
                   sizeof(ot_aidetect_object) * kMaxObjectsPerClass);
        }
        m.result_inited = true;
    }

    void aidetect::clear_result(ModelCtx& m)
    {
        for(td_u32 i = 0; i < m.result.class_num; ++i)
        {
            m.result.object_class[i].object_num = 0;
            if(m.result.object_class[i].objects && m.result.object_class[i].object_capacity > 0)
            {
                memset(m.result.object_class[i].objects, 0,
                       sizeof(ot_aidetect_object) * m.result.object_class[i].object_capacity);
            }
        }
    }

    void aidetect::free_result(ModelCtx& m)
    {
        if(!m.result_inited)
        {
            return;
        }
        for(td_u32 i = 0; i < m.result.class_num; ++i)
        {
            if(m.result.object_class[i].objects != TD_NULL)
            {
                free(m.result.object_class[i].objects);
                m.result.object_class[i].objects = TD_NULL;
            }
        }
        m.result_inited = false;
    }

    void aidetect::merge_result(ModelCtx& m, td_u32 frame_w, td_u32 frame_h,
                                svp_npu_rect_info_t* rect_info)
    {
        if(frame_w == 0 || frame_h == 0)
        {
            return;
        }
        const float ref_w = rect_info->frame_width > 0 ? (float)rect_info->frame_width : (float)frame_w;
        const float ref_h = rect_info->frame_height > 0 ? (float)rect_info->frame_height : (float)frame_h;
        const float sx = ref_w / (float)frame_w;
        const float sy = ref_h / (float)frame_h;

        for(td_u32 c = 0; c < m.result.class_num; ++c)
        {
            const auto& cls = m.result.object_class[c];
            td_u16 class_id = 0;
            const char* label = nullptr;
            if(!map_aidetect_class((td_u32)cls.class_type, &class_id, &label))
            {
                continue;
            }
            for(td_u32 j = 0; j < cls.object_num; ++j)
            {
                if(rect_info->num >= SVP_RECT_NUM)
                {
                    return;
                }
                const auto& obj = cls.objects[j];
                if(obj.detect_rect.width == 0 || obj.detect_rect.height == 0)
                {
                    continue;
                }
                float x0 = (float)obj.detect_rect.x * sx;
                float y0 = (float)obj.detect_rect.y * sy;
                float x1 = ((float)obj.detect_rect.x + (float)obj.detect_rect.width) * sx;
                float y1 = ((float)obj.detect_rect.y + (float)obj.detect_rect.height) * sy;
                x0 = std::clamp(x0, 0.0f, ref_w - 1.0f);
                y0 = std::clamp(y0, 0.0f, ref_h - 1.0f);
                x1 = std::clamp(x1, x0 + 1.0f, ref_w);
                y1 = std::clamp(y1, y0 + 1.0f, ref_h);
                const td_u32 px0 = (td_u32)x0 & ~1u;
                const td_u32 py0 = (td_u32)y0 & ~1u;
                const td_u32 px1 = (td_u32)x1 & ~1u;
                const td_u32 py1 = (td_u32)y1 & ~1u;
                if(px1 <= px0 || py1 <= py0)
                {
                    continue;
                }
                auto& r = rect_info->rect[rect_info->num];
                memset(&r, 0, sizeof(r));
                r.class_id = class_id;
                r.score = std::isfinite(obj.detect_confidence)
                    ? std::clamp(obj.detect_confidence, 0.0f, 1.0f) : 0.0f;
                std::snprintf(r.label, sizeof(r.label), "%s", label);
                r.point[0].x = px0; r.point[0].y = py0;
                r.point[1].x = px1; r.point[1].y = py0;
                r.point[2].x = px1; r.point[2].y = py1;
                r.point[3].x = px0; r.point[3].y = py1;
                rect_info->num++;
            }
        }
    }

    void aidetect::draw_rects(const ot_video_frame_info* frame_info,
                              const svp_npu_rect_info_t* rect_info)
    {
        if(!frame_info || !rect_info || rect_info->num == 0)
        {
            return;
        }
        ot_vgs_handle vgs_handle = -1;
        if(ss_mpi_vgs_begin_job(&vgs_handle) != TD_SUCCESS)
        {
            return;
        }
        ot_vgs_task_attr vgs_task;
        memset(&vgs_task, 0, sizeof(vgs_task));
        memcpy(&vgs_task.img_out, frame_info, sizeof(ot_video_frame_info));
        memcpy(&vgs_task.img_in, frame_info, sizeof(ot_video_frame_info));

        for(td_u16 i = 0; i < rect_info->num; ++i)
        {
            const auto& r = rect_info->rect[i];
            ot_cover cover;
            memset(&cover, 0, sizeof(cover));
            cover.type = OT_COVER_RECT;
            cover.color = (r.class_id == 0) ? 0x0000FF00 :
                          (r.class_id == 15) ? 0x00FFFF00 : 0x000080FF;
            cover.rect_attr.is_solid = TD_FALSE;
            cover.rect_attr.thick = 2;
            const td_u32 x = (td_u32)r.point[0].x;
            const td_u32 y = (td_u32)r.point[0].y;
            const td_u32 w = (td_u32)r.point[1].x > x ? (td_u32)r.point[1].x - x : 0;
            const td_u32 h = (td_u32)r.point[3].y > y ? (td_u32)r.point[3].y - y : 0;
            if(w == 0 || h == 0)
            {
                continue;
            }
            cover.rect_attr.rect.x = ROUND_DOWN(x, 2);
            cover.rect_attr.rect.y = ROUND_DOWN(y, 2);
            cover.rect_attr.rect.width = ROUND_UP(w, 2);
            cover.rect_attr.rect.height = ROUND_UP(h, 2);
            if(ss_mpi_vgs_add_cover_task(vgs_handle, &vgs_task, &cover, 1) != TD_SUCCESS)
            {
                DEV_WRITE_LOG_ERROR("ss_mpi_vgs_add_cover_task failed");
                ss_mpi_vgs_cancel_job(vgs_handle);
                return;
            }
        }
        if(ss_mpi_vgs_end_job(vgs_handle) != TD_SUCCESS)
        {
            ss_mpi_vgs_cancel_job(vgs_handle);
        }
    }

    bool aidetect::start(ot_venc_chn svc_venc_chn)
    {
        td_s32 ret;
        (void)svc_venc_chn;

        if(m_is_start)
        {
            return false;
        }
        if(m_models.empty())
        {
            DEV_WRITE_LOG_ERROR("aidetect: no model configured");
            return false;
        }
        std::shared_ptr<vi_isp> viisp = std::dynamic_pointer_cast<vi_isp>(m_vi_ptr);
        if(!viisp)
        {
            return false;
        }
        m_vpss_grp = m_vi_ptr->vpss_grp();

        for(size_t i = 0; i < m_models.size(); ++i)
        {
            if(!start_model(m_models[i], i))
            {
                for(size_t j = 0; j <= i && j < m_models.size(); ++j)
                {
                    stop_model(m_models[j]);
                }
                return false;
            }
        }

        const td_u32 w = m_models[0].info.size.width;
        const td_u32 h = m_models[0].info.size.height;
        m_venc_chn_attr.venc_attr.max_pic_width = w;
        m_venc_chn_attr.venc_attr.max_pic_height = h;
        m_venc_chn_attr.venc_attr.pic_width = w;
        m_venc_chn_attr.venc_attr.pic_height = h;
        m_venc_chn_attr.venc_attr.buf_size = w * h * 3 / 4;

        if(m_venc_chn < 0 || m_venc_chn >= OT_VENC_MAX_CHN_NUM)
        {
            DEV_WRITE_LOG_ERROR("invalid venc chn %d", m_venc_chn);
            for(auto& m : m_models) stop_model(m);
            return false;
        }
        ret = ss_mpi_venc_create_chn(m_venc_chn, &m_venc_chn_attr);
        if(ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_venc_create_chn[%d] failed with %#x", m_venc_chn, ret);
            for(auto& m : m_models) stop_model(m);
            return false;
        }
        ot_venc_start_param start_param;
        memset(&start_param, 0, sizeof(start_param));
        start_param.recv_pic_num = -1;
        ret = ss_mpi_venc_start_chn(m_venc_chn, &start_param);
        if(ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_venc_start_chn failed with %#x", ret);
            ss_mpi_venc_destroy_chn(m_venc_chn);
            for(auto& m : m_models) stop_model(m);
            return false;
        }

        m_is_start = true;
        m_venc_thread = std::thread(&aidetect::on_venc_process, this);
        m_thread = std::thread(&aidetect::on_process, this);
        return true;
    }

    void aidetect::stop()
    {
        if(!m_is_start)
        {
            return;
        }
        m_is_start = false;
        if(m_thread.joinable())
        {
            m_thread.join();
        }
        if(m_venc_thread.joinable())
        {
            m_venc_thread.join();
        }

        if(m_venc_chn >= 0 && m_venc_chn < OT_VENC_MAX_CHN_NUM)
        {
            ss_mpi_venc_stop_chn(m_venc_chn);
            ss_mpi_venc_destroy_chn(m_venc_chn);
        }
        for(auto& m : m_models)
        {
            stop_model(m);
        }
    }

    void aidetect::process_video_stream(ot_venc_stream* pstream)
    {
        if(!pstream || !pstream->pack || pstream->pack_cnt == 0)
        {
            return;
        }
        ipc_mini::util::stream_head sh;
        memset(&sh, 0, sizeof(sh));
        sh.type = STREAM_NALU_SLICE;

        for(td_u32 i = 0; i < pstream->pack_cnt && sh.nalu_count < MAX_STREAM_NALU_COUNT; ++i)
        {
            const auto& pack = pstream->pack[i];
            if(!pack.addr || pack.offset > pack.len)
            {
                continue;
            }
            const td_u32 es_len = pack.len - pack.offset;
            if(es_len < 5)
            {
                continue;
            }
            char* es_buf = reinterpret_cast<char*>(pack.addr + pack.offset);
            const int32_t es_type = es_buf[4] & 0x1f;
            if(es_type == 0x7 || es_type == 0x8 || es_type == 0x1 || es_type == 0x5)
            {
                sh.nalu[sh.nalu_count].data = (uint8_t*)es_buf;
                sh.nalu[sh.nalu_count].size = es_len;
                sh.nalu[sh.nalu_count].time_stamp = pack.pts / 1000;
                sh.nalu_count++;
            }
        }
        if(sh.nalu_count > 0)
        {
            post_stream_to_observer(shared_from_this(), &sh, NULL, 0);
        }
    }

    void aidetect::on_venc_process()
    {
        fd_set read_fds;
        struct timeval time_val;
        td_s32 ret;
        ot_venc_stream stream;
        ot_venc_chn_status stat;
        td_s32 venc_fd = ss_mpi_venc_get_fd(m_venc_chn);

        while(m_is_start)
        {
            FD_ZERO(&read_fds);
            FD_SET(venc_fd, &read_fds);
            time_val.tv_sec = 0;
            time_val.tv_usec = 10000;
            ret = select(venc_fd + 1, &read_fds, NULL, NULL, &time_val);
            if(ret < 0)
            {
                DEV_WRITE_LOG_ERROR("select failed with %#x!", ret);
                break;
            }
            else if(ret == 0)
            {
                continue;
            }

            memset(&stream, 0, sizeof(stream));
            ret = ss_mpi_venc_query_status(m_venc_chn, &stat);
            if(ret != TD_SUCCESS)
            {
                DEV_WRITE_LOG_ERROR("ss_mpi_venc_query_status failed with %#x", ret);
                continue;
            }
            if(stat.cur_packs == 0)
            {
                continue;
            }

            stream.pack = (ot_venc_pack*)malloc(sizeof(ot_venc_pack) * stat.cur_packs);
            if(stream.pack == NULL)
            {
                DEV_WRITE_LOG_ERROR("malloc memory failed!");
                break;
            }
            stream.pack_cnt = stat.cur_packs;
            ret = ss_mpi_venc_get_stream(m_venc_chn, &stream, TD_TRUE);
            if(ret != TD_SUCCESS)
            {
                free(stream.pack);
                stream.pack = NULL;
                DEV_WRITE_LOG_ERROR("ss_mpi_venc_get_stream failed with %#x", ret);
                continue;
            }
            process_video_stream(&stream);
            ss_mpi_venc_release_stream(m_venc_chn, &stream);
            free(stream.pack);
            stream.pack = NULL;
        }
        DEV_WRITE_LOG_INFO("aidetect venc thread exit");
    }

    void aidetect::on_process()
    {
        svp_npu_rect_info_t rect_info;
        /* 参考坐标系 = 主模型输入分辨率；其它模型结果按比例归一后换算到该坐标系。 */
        const td_u32 ref_w = m_models[0].info.size.width;
        const td_u32 ref_h = m_models[0].info.size.height;
        std::vector<ipc_mini::util::check_interval> log_ci(m_models.size());

        while(m_is_start)
        {
            memset(&rect_info, 0, sizeof(rect_info));
            rect_info.frame_width = ref_w;
            rect_info.frame_height = ref_h;

            ot_video_frame_info primary_frame;
            memset(&primary_frame, 0, sizeof(primary_frame));
            bool have_primary = false;

            for(size_t i = 0; i < m_models.size() && m_is_start; ++i)
            {
                auto& m = m_models[i];
                ot_video_frame_info frame;
                memset(&frame, 0, sizeof(frame));
                td_s32 ret = ss_mpi_vpss_get_chn_frame(m_vpss_grp, m.vpss_chn, &frame, 200);
                if(ret != TD_SUCCESS)
                {
                    continue;
                }
                clear_result(m);
                ret = ss_mpi_aidetect_process(m.chn, &frame.video_frame, &m.result);
                if(ret == TD_SUCCESS)
                {
                    merge_result(m, frame.video_frame.width, frame.video_frame.height, &rect_info);
                }
                else
                {
                    DEV_WRITE_LOG_ERROR("ss_mpi_aidetect_process[%d] failed with %#x", (int)m.chn, ret);
                }
                /* 每 5 秒一次各模型原始目标数：有目标才记 info（确认检测在跑），
                 * objects==0 降为 debug——板端串口日志慢，空场景周期日志只增负担。 */
                if(log_ci[i].interval() >= 5000)
                {
                    td_u32 objs = 0;
                    for(td_u32 c = 0; c < m.result.class_num; ++c)
                    {
                        objs += m.result.object_class[c].object_num;
                    }
                    if(objs > 0)
                    {
                        DEV_WRITE_LOG_INFO("aidetect[%d] frame=%ux%u objects=%u", (int)m.chn,
                                           frame.video_frame.width, frame.video_frame.height,
                                           objs);
                    }
                    else
                    {
                        DEV_WRITE_LOG_DEBUG("aidetect[%d] frame=%ux%u objects=0", (int)m.chn,
                                            frame.video_frame.width, frame.video_frame.height);
                    }
                    for(td_u32 c = 0; c < m.result.class_num; ++c)
                    {
                        for(td_u32 j = 0; j < m.result.object_class[c].object_num; ++j)
                        {
                            const auto& o = m.result.object_class[c].objects[j];
                            DEV_WRITE_LOG_DEBUG(
                                "aidetect[%d] cls=%d conf=%.2f track=%u status=%d",
                                (int)m.chn, (int)m.result.object_class[c].class_type,
                                o.detect_confidence, o.track_id, (int)o.track_status);
                        }
                    }
                    log_ci[i].set_beg();
                }
                if(i == 0)
                {
                    primary_frame = frame;
                    have_primary = true;
                }
                else
                {
                    ss_mpi_vpss_release_chn_frame(m_vpss_grp, m.vpss_chn, &frame);
                }
            }
            if(!m_is_start)
            {
                if(have_primary)
                {
                    ss_mpi_vpss_release_chn_frame(m_vpss_grp, m_models[0].vpss_chn, &primary_frame);
                }
                break;
            }

            if(m_detection_hook)
            {
                m_detection_hook(rect_info);
            }
            if(have_primary)
            {
                draw_rects(&primary_frame, &rect_info);
                ss_mpi_venc_send_frame(m_venc_chn, &primary_frame, 1000);
                ss_mpi_vpss_release_chn_frame(m_vpss_grp, m_models[0].vpss_chn, &primary_frame);
            }
            else
            {
                usleep(5000);
            }
        }

    }

}}//namespace
