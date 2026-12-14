#pragma once
#include "common.hpp"
namespace wing {
class Hardware {
public:
 virtual ~Hardware() = default;
 virtual json probe(const std::vector<int>& extra_vcp = {}) = 0;
 virtual json read(const std::string& monitor_id, const std::vector<int>& extra_vcp = {}) = 0;
 virtual Outcome set_display(const std::string& id, const json& settings) = 0;
 virtual Outcome set_hdr(const std::string& id, bool enabled) = 0;
 virtual Outcome set_nvidia(const std::string& id, const json& settings) = 0;
 virtual Outcome set_vcp(const std::string& id, int code, uint32_t value) = 0;
};
class NativeHardware final : public Hardware {
public:
 json probe(const std::vector<int>& extra_vcp = {}) override;
 json read(const std::string& monitor_id, const std::vector<int>& extra_vcp = {}) override;
 Outcome set_display(const std::string& id, const json& settings) override;
 Outcome set_hdr(const std::string& id, bool enabled) override;
 Outcome set_nvidia(const std::string& id, const json& settings) override;
 Outcome set_vcp(const std::string& id, int code, uint32_t value) override;
};
// Each monitor record: id,gdi_name,name,edid,display(width,height,refresh_num,refresh_den,hdr,hdr_supported),modes[],nvidia(status,bpc,format,range),vcp{hexcode:{readable,current,maximum,error}},capabilities,icc.
}
