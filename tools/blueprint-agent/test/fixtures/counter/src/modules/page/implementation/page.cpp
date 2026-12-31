#include "modules/page/contract.h"
#include <QLCDNumber>
#include <QPushButton>
#include <QVBoxLayout>

namespace Blueprint_Runtime {
std::unique_ptr<Module_3660315a9af3df25> createModule_3660315a9af3df25(const Inputs &inputs, QWidget *parent) {
    auto page = std::make_unique<Module_3660315a9af3df25>(parent);
    auto *layout = new QVBoxLayout(page.get());
    const int initial = inputs.value(QStringLiteral("count")).toInt();
    auto *display = new QLCDNumber(10, page.get());
    display->display(initial);
    layout->addWidget(display);

    auto *add = new QPushButton(inputs.value(QStringLiteral("message")).toString(), page.get());
    QObject::connect(add, &QPushButton::clicked, display, [display] {
        constexpr int step = 20;
        display->display(display->value() + step);
    });
    layout->addWidget(add);
    return page;
}
}
