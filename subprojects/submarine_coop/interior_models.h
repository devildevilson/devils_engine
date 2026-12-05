#pragma once

#include "console.h"
#include "interior.h"
#include "primitive_view.h"

namespace submarine_coop::interior {

void draw_equipment(std::vector<devils_engine::phy03::primitive_view::vertex>&, const cabin_state&, const operator_state&,
                    bool overview);

}
