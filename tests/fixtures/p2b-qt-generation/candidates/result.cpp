#include "modules/result/contract.h"
#include <QLabel>
#include <QVBoxLayout>
namespace Blueprint_P2B_Qt_Runtime {
class ResultPage final : public Module_f6a214f7a5fcda0c {
public:
    ResultPage(const Inputs &inputs, QWidget *parent) : Module_f6a214f7a5fcda0c(parent) {
        auto *layout = new QVBoxLayout(this);
        auto *label = new QLabel(inputs.value(QStringLiteral("message")).toString(), this);
        label->setObjectName(QStringLiteral("p2bResultMessage"));
        layout->addWidget(label);
        auto *count = new QLabel(QString::number(inputs.value(QStringLiteral("count")).toInt()), this);
        count->setObjectName(QStringLiteral("p2bResultCount"));
        layout->addWidget(count);
    }
};
std::unique_ptr<Module_f6a214f7a5fcda0c> createModule_f6a214f7a5fcda0c(const Inputs &inputs, QWidget *parent) {
    return std::make_unique<ResultPage>(inputs, parent);
}
}
