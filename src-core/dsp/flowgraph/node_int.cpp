#include "node_int.h"
#include "flowgraph.h"
#include "imgui/imgui.h"

namespace satdump
{
    namespace ndsp
    {
        namespace flowgraph
        {
            NodeInternal::NodeInternal(const Flowgraph *f, std::shared_ptr<ndsp::Block> b) : f((Flowgraph *)f), blk(b)
            {
                optdisp = std::make_unique<ndsp::OptDisplayerWarper>(blk);
                optdisp->setShowStats(true);
            }

            bool NodeInternal::render()
            {
                // Limit width. Might need to change that later?
                ImGui::PushItemWidth(200);
                bool r = optdisp->draw();
                ImGui::PopItemWidth();

                return r;
            }

            nlohmann::json NodeInternal::getP() { return blk->get_cfg(); }

            bool NodeInternal::setP(nlohmann::json p)
            {
                // RES_ERR is above RES_IOUPD, so the IO change must be tracked separately
                bool io_changed = false;
                blk->set_cfg_io(p, io_changed);
                optdisp->update();
                return io_changed;
            }
        } // namespace flowgraph
    } // namespace ndsp
} // namespace satdump