#ifndef dev_svp_include_h
#define dev_svp_include_h

#include <ot_type.h>
#include <svp_acl.h>
#include <svp_acl_mdl.h>
#include <svp_acl_rt.h>
#include <svp_acl_ext.h>

#include "dev_std.h"
#include "stream_observer.h"

#include <memory>
#include <string>

namespace hisilicon{namespace dev{

#define SVP_RECT_POINT_NUM 4
#define SVP_RECT_NUM 64

    typedef struct
    {
        td_u16 class_id;
        float score;
        ot_point point[SVP_RECT_POINT_NUM];
        char label[24];
    }svp_npu_rect_t;

    typedef struct
    {
        td_u16 num;
        td_u32 frame_width;
        td_u32 frame_height;
        svp_npu_rect_t rect[SVP_RECT_NUM];
    }svp_npu_rect_info_t;

    /** SVP/NPU 检测器公共接口（yolov8 / aidetect 两种后端）。 */
    class svp_detector
        : public ipc_mini::util::stream_obj
        , public ipc_mini::util::stream_post
        , public std::enable_shared_from_this<svp_detector>
    {
        public:
            svp_detector(const std::string& name, int32_t chn, int32_t stream_id)
                : ipc_mini::util::stream_obj(name, chn, stream_id)
            {
            }
            ~svp_detector() override = default;

            virtual bool start(ot_venc_chn svc_venc_chn) = 0;
            virtual void stop() = 0;
            virtual int32_t venc_w() = 0;
            virtual int32_t venc_h() = 0;
            virtual void set_detection_hook(
                std::function<void(const svp_npu_rect_info_t&)> hook) = 0;
    };

    class svp 
    {
        public:
            static bool init(const char* cfg_file);
            static void release();
    };

}}//namespace

#endif
