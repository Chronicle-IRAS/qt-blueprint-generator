#include "modules/compute/contract.h"
#include <stdexcept>
namespace Blueprint_P2B_Qt_Runtime {
class ComputeValues final : public Module_b04a12f6483ea24a {
public:
    using Module_b04a12f6483ea24a::Module_b04a12f6483ea24a;
    Outputs execute(const Inputs &inputs) override {
        if (!inputs.isEmpty()) throw std::runtime_error("compute inputs must be empty");
        return {{QStringLiteral("message"), QStringLiteral("P2B runtime")},
                {QStringLiteral("count"), 2}};
    }
};
std::unique_ptr<Module_b04a12f6483ea24a> createModule_b04a12f6483ea24a(QObject *parent) {
    return std::make_unique<ComputeValues>(parent);
}
}
