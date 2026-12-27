#include "dev_sys.h"
#include "dev_osd.h"
#include "dev_log.h"
#include "font_renderer.h"

namespace hisilicon{namespace dev{

        osd::osd(int32_t x,int32_t y,int32_t font_size,ot_venc_chn venc_h)
        :m_x(x),m_y(y),m_font_size(font_size),m_venc_h(venc_h),m_is_start(false)
    {
        m_font_bg_color = rgb24to1555(0,0,0,0);
        m_font_fg_color = rgb24to1555(255,255,255,1);
        m_font_outline_color = rgb24to1555(0,0,0,1);

        memset(&m_rgn_attr,0,sizeof(m_rgn_attr));
        m_rgn_attr.type = OT_RGN_OVERLAY; 
        m_rgn_attr.attr.overlay.pixel_format = OT_PIXEL_FORMAT_ARGB_1555;
        m_rgn_attr.attr.overlay.bg_color = m_font_bg_color;
        m_rgn_attr.attr.overlay.canvas_num = 2;

        memset(&m_rgn_chn_attr,0,sizeof(m_rgn_chn_attr));
        m_rgn_chn_attr.is_show = TD_TRUE;
        m_rgn_chn_attr.type = OT_RGN_OVERLAY;
        m_rgn_chn_attr.attr.overlay_chn.point.x = m_x;
        m_rgn_chn_attr.attr.overlay_chn.point.y = m_y;
        m_rgn_chn_attr.attr.overlay_chn.bg_alpha = 0;
        m_rgn_chn_attr.attr.overlay_chn.fg_alpha = 255;
        m_rgn_chn_attr.attr.overlay_chn.layer = 0; 
        m_rgn_chn_attr.attr.overlay_chn.qp_info.is_abs_qp = TD_FALSE;
        m_rgn_chn_attr.attr.overlay_chn.qp_info.qp_val = 0;
        m_rgn_chn_attr.attr.overlay_chn.qp_info.enable = TD_FALSE;
        m_rgn_chn_attr.attr.overlay_chn.dst = OT_RGN_ATTACH_JPEG_MAIN;

        m_rgn_h = sys::alloc_rgn_handle();
    }

    osd::~osd()
    {
        stop();
    }

    bool osd::init()
    {
        if(!g_freetype.init())
        {
            DEV_WRITE_LOG_ERROR("freetype init failed");
            return false;
        }

        return true;
    }

    void osd::release()
    {
        g_freetype.release();
    }

    void osd::set_frame_size(int32_t w,int32_t h)
    {
        m_frame_w = w;
        m_frame_h = h;
    }

    bool osd::start()
    {
        if(m_is_start ||
           m_rgn_h == static_cast<ot_rgn_handle>(OT_INVALID_HANDLE))
        {
            return false;
        }

        /* SDK 要求叠加区域坐标/尺寸 2 对齐，且落在画面内；否则 attach 报 ILLEGAL_PARAM
         * （0xa0038007）。用户拖拽可能落在奇数像素或贴边，这里统一收敛。 */
        const int32_t area_w = static_cast<int32_t>(m_rgn_attr.attr.overlay.size.width);
        const int32_t area_h = static_cast<int32_t>(m_rgn_attr.attr.overlay.size.height);
        if(m_frame_w > 0 && m_x + area_w > m_frame_w)
        {
            m_x = m_frame_w - area_w;
        }
        if(m_frame_h > 0 && m_y + area_h > m_frame_h)
        {
            m_y = m_frame_h - area_h;
        }
        if(m_x < 0)
        {
            m_x = 0;
        }
        if(m_y < 0)
        {
            m_y = 0;
        }
        m_x &= ~1;
        m_y &= ~1;
        m_rgn_chn_attr.attr.overlay_chn.point.x = m_x;
        m_rgn_chn_attr.attr.overlay_chn.point.y = m_y;

        td_s32 ret = ss_mpi_rgn_create(m_rgn_h,&m_rgn_attr);
        if(ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_rgn_create failed with 0x%x",ret);
            return false;
        }

        ot_mpp_chn src_chn;
        src_chn.mod_id = OT_ID_VENC;
        src_chn.dev_id = 0;
        src_chn.chn_id = m_venc_h;

        ret = ss_mpi_rgn_attach_to_chn(m_rgn_h, &src_chn, &m_rgn_chn_attr);
        if(ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_rgn_attach_to_chn failed with 0x%x",ret);
            ss_mpi_rgn_destroy(m_rgn_h);
            return false;
        }

        m_is_start = true;
        return true;
    }

    void osd::stop()
    {
        if(!m_is_start)
        {
            if(m_rgn_h != static_cast<ot_rgn_handle>(OT_INVALID_HANDLE))
            {
                sys::free_rgn_handle(m_rgn_h);
                m_rgn_h = OT_INVALID_HANDLE;
            }
            return ;
        }

        ot_mpp_chn src_chn;
        src_chn.mod_id = OT_ID_VENC;
        src_chn.dev_id = 0;
        src_chn.chn_id = m_venc_h;

        ss_mpi_rgn_detach_from_chn(m_rgn_h, &src_chn);
        ss_mpi_rgn_destroy(m_rgn_h); 

        sys::free_rgn_handle(m_rgn_h);
        m_rgn_h = OT_INVALID_HANDLE;
        m_is_start = false;
    }

    osd_date::osd_date(const time_osd_options& opt,ot_venc_chn venc_h)
        :osd(opt.x,opt.y,opt.font_size,venc_h),m_opt(opt)
    {
        if(m_opt.color == "black")
        {
            m_font_fg_color = rgb24to1555(0,0,0,1);
            m_font_outline_color = rgb24to1555(255,255,255,1);
        }
        m_last_date_str[0] = '\0';
    }

    osd_date::~osd_date()
    {
    }

    std::string osd_date::compose_text(const struct tm& cur) const
    {
        std::string text;
        auto append = [&text](const std::string& part) {
            if(part.empty())
            {
                return;
            }
            if(!text.empty())
            {
                text += " ";
            }
            text += part;
        };

        /* 时间叠加层只画日期/时间；通道名称是独立的叠加层（osd_name，右下角） */
        if(m_opt.show_date)
        {
            char buf[32];
            strftime(buf,sizeof(buf),"%Y-%m-%d",const_cast<struct tm*>(&cur));
            append(buf);
        }
        if(m_opt.show_time)
        {
            char buf[32];
            strftime(buf,sizeof(buf),"%H:%M:%S",const_cast<struct tm*>(&cur));
            append(buf);
        }
        return text;
    }

    bool osd_date::start()
    {
        time_t cur_tm = time(NULL);
        struct tm cur;
        localtime_r(&cur_tm,&cur);

        const std::string data_str = compose_text(cur);
        if(data_str.empty())
        {
            DEV_WRITE_LOG_ERROR("osd text is empty, skip osd start");
            return false;
        }

        int32_t area_w;
        int32_t area_h;
        g_freetype.get_width(data_str.c_str(),m_font_size,&area_w);
        area_w = ROUND_UP(area_w,64);
        area_h = ROUND_UP(m_font_size + 4,2);
        //printf("area_w=%d,area_h=%d\n",area_w,area_h);

        m_rgn_attr.attr.overlay.size.width = area_w;
        m_rgn_attr.attr.overlay.size.height = area_h;

        if(!osd::start())
        {
            return false;
        }

        m_last_date_str[0] = '\0';
        m_thd = std::thread(std::bind(&osd_date::on_refresh,this));
        return true;
    }

    void osd_date::on_refresh()
    {
        time_t last_tm = 0;
        time_t cur_tm;
        struct tm cur;
        char cur_osd_date_str[128] = {0};
        td_s32 ret;
        ot_rgn_canvas_info canvas_info;

        while(m_is_start)
        {
            cur_tm = time(NULL);
            if(cur_tm == last_tm)
            {
                usleep(100000);
                continue;
            }

            last_tm = cur_tm;

            localtime_r(&cur_tm,&cur);
            const std::string text = compose_text(cur);
            if(text.empty())
            {
                continue;
            }
            std::snprintf(cur_osd_date_str,sizeof(cur_osd_date_str),"%s",text.c_str());

            ret = ss_mpi_rgn_get_canvas_info(m_rgn_h, &canvas_info);
            if (ret != TD_SUCCESS)
            {
                DEV_WRITE_LOG_ERROR("ss_mpi_rgn_get_canvas_info failed with error 0x%x", ret);
                return ;
            }

            if(strlen(m_last_date_str) == 0)
            {
                //printf("chn=%d,stream=%d,area_w=%d,area_h=%d,%d,%d\n",chn,stream,g_osd_date_info[chn][stream].area_w,g_osd_date_info[chn][stream].area_h,stCanvasInfo.stSize.u32Width,stCanvasInfo.stSize.u32Height);
                g_freetype.show_string(
                        cur_osd_date_str,
                        m_rgn_attr.attr.overlay.size.width,
                        m_rgn_attr.attr.overlay.size.height,
                        m_font_size,
                        (unsigned char*)canvas_info.virt_addr,
                        canvas_info.size.width * canvas_info.size.height * 2,
                        m_font_bg_color,
                        m_font_fg_color,
                        m_font_outline_color);
            }
            else
            {
                g_freetype.show_string_compare(
                        m_last_date_str,
                        cur_osd_date_str,
                        m_rgn_attr.attr.overlay.size.width,
                        m_rgn_attr.attr.overlay.size.height,
                        m_font_size,
                        (unsigned char*)canvas_info.virt_addr, 
                        canvas_info.size.width * canvas_info.size.height * 2,
                        m_font_bg_color,
                        m_font_fg_color,
                        m_font_outline_color);
            }

            std::snprintf(m_last_date_str, sizeof(m_last_date_str), "%s",
                          cur_osd_date_str);

            ret = ss_mpi_rgn_update_canvas(m_rgn_h);
            if (ret != TD_SUCCESS)
            {
                DEV_WRITE_LOG_ERROR("ss_mpi_rgn_update_canvas failed with error 0x%x", ret);
                break;
            }
        }

        DEV_WRITE_LOG_INFO("osd date thread exit");
    }

    void osd_date::stop()
    {
        if(!m_is_start)
        {
            return;
        }
        m_is_start = false;
        if(m_thd.joinable())
        {
            m_thd.join();
        }

        ot_mpp_chn src_chn;
        src_chn.mod_id = OT_ID_VENC;
        src_chn.dev_id = 0;
        src_chn.chn_id = m_venc_h;

        ss_mpi_rgn_detach_from_chn(m_rgn_h, &src_chn);
        ss_mpi_rgn_destroy(m_rgn_h);
        sys::free_rgn_handle(m_rgn_h);
        m_rgn_h = OT_INVALID_HANDLE;
    }

    osd_name::osd_name(int32_t x,int32_t y,int32_t font_size,ot_venc_chn venc_h,const char* name,
                       const std::string& color)
        :osd(x,y,font_size,venc_h),m_name(name)
    {
        if(color == "black")
        {
            m_font_fg_color = rgb24to1555(0,0,0,1);
            m_font_outline_color = rgb24to1555(255,255,255,1);
        }
    }

    osd_name::~osd_name()
    {
        stop();
    }

    bool osd_name::start()
    {
        td_s32 ret;
        int32_t area_w;
        int32_t area_h;
        g_freetype.get_width(m_name.c_str(),m_font_size,&area_w);
        area_w = ROUND_UP(area_w,64);
        area_h = ROUND_UP(m_font_size + 4,2);
        //printf("area_w=%d,area_h=%d\n",area_w,area_h);

        m_rgn_attr.attr.overlay.size.width = area_w;
        m_rgn_attr.attr.overlay.size.height = area_h;

        /* 负坐标 = 自动贴右下角（留 32px 边距）；越界/奇偶对齐由 osd::start 统一处理 */
        if(m_x < 0 && m_frame_w > 0)
        {
            m_x = m_frame_w - area_w - 32;
        }
        if(m_y < 0 && m_frame_h > 0)
        {
            m_y = m_frame_h - area_h - 32;
        }

        if(!osd::start())
        {
            return false;
        }

        ot_rgn_canvas_info canvas_info;
        ret = ss_mpi_rgn_get_canvas_info(m_rgn_h, &canvas_info);
        if (ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_rgn_get_canvas_info failed with error 0x%x", ret);
            osd::stop();
            return false;
        }

        g_freetype.show_string(
                m_name.c_str(),
                m_rgn_attr.attr.overlay.size.width,
                m_rgn_attr.attr.overlay.size.height,
                m_font_size,
                (unsigned char*)canvas_info.virt_addr,
                canvas_info.size.width * canvas_info.size.height * 2,
                m_font_bg_color,
                m_font_fg_color,
                m_font_outline_color);

        ret = ss_mpi_rgn_update_canvas(m_rgn_h);
        if (ret != TD_SUCCESS)
        {
            DEV_WRITE_LOG_ERROR("ss_mpi_rgn_update_canvas failed with error 0x%x", ret);
            osd::stop();
            return false;
        }

        return true;
    }

    void osd_name::stop()
    {
        osd::stop();
    }

}}//namespace


