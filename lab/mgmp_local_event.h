#pragma once
#include "mgmp_control_wire.h"
#include "json.hpp"
namespace mgmp::control {
inline constexpr char chest_handler[]=
    ".?AV?$_Func_impl_no_alloc@V<lambda_4>@?L@??init@Shop@glaiel@@QEAAXV?$basic_string@DU?$char_traits@D@std@@"
    "V?$allocator@D@2@@std@@V?$vector@UShopItem@glaiel@@V?$allocator@UShopItem@glaiel@@@std@@@6@_N@Z@X$$V@std@@";
bool event_page(uint64_t run,bool treasure=false);
nlohmann::json shop_snapshot(bool chest);
nlohmann::json event_snapshot();
struct EventClick {
    const void *screen=nullptr,*option=nullptr;
    bool press=false;
};
const char* event_button(Op,const Arguments&,const void* button,EventClick&);
bool select_event(const EventClick&,void* button,uint64_t sequence,void (*native)(void*,bool));
} // namespace mgmp::control
