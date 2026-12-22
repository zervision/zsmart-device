#ifndef dev_snap_include_h
#define dev_snap_include_h

#include "dev_std.h"
#include "dev_vi.h"
#include "dev_vi_isp.h"
#include <vector>

namespace hisilicon{namespace dev{

    class snap 
    {
        public:
            snap(std::shared_ptr<vi> vi_ptr);
            virtual ~snap();

            bool start();
            void stop();

            bool is_start();

            bool trigger(const char* path,int32_t quality,const char* str_info);
            /** 抓拍一帧 JPEG 到内存（不经磁盘）。 */
            bool trigger_buf(std::vector<uint8_t>& out,int32_t quality,const char* str_info);

        private:
            bool capture(ot_venc_stream* stream,int32_t quality,const char* str_info);
            void finish(ot_venc_stream* stream);
            std::shared_ptr<vi> m_vi_ptr;
            ot_venc_chn m_venc_chn;
            ot_venc_chn_attr m_venc_chn_attr;
            bool m_bstart;
    };

}}//namespace

#endif
