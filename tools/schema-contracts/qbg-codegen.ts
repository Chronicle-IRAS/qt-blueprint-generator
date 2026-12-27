import type { QtExecutionStepIR, QtTargetIR } from "./qt-target-adapter.js";

export interface Artifact {
  readonly path: string;
  readonly content: string;
  /** Seed once. A later compile must never replace user implementation files. */
  readonly protected: boolean;
}

// Only identifiers, portable module IDs and Qt types from QtTargetAdapter are
// interpolated as code. Keep arbitrary user labels out of C++ and CMake syntax.
function text(value: string): string {
  // QString::fromUtf8 consumes an initial BOM. A leading U+FEFF is data
  // inside a JSON string, so decode with a guard and remove just that guard.
  const guard = value.startsWith("\uFEFF");
  const hex = Buffer.from(guard ? " " + value : value).toString("hex");
  const literal = hex.match(/.{1,4096}/g)?.join('"\n"') ?? "";
  return `QString::fromUtf8(QByteArray::fromHex("${literal}"))${guard ? ".mid(1)" : ""}`;
}

const types = `#pragma once
#include <QByteArray>
#include <QStringList>
#include <QVariantMap>

namespace Blueprint_Runtime {
using Inputs = QVariantMap;
using Outputs = QVariantMap;
}
`;

// Keep the default output shape in the regenerated contract, not in the file
// the user edits. Pass through an input only if its name and type both match.
function defaultOutputs(step: QtExecutionStepIR): string {
  const inputs = new Map(step.inputs.map(p => [p.name, p.qtType]));
  const values = step.outputs.map(port => {
    const key = text(port.name);
    const value = inputs.get(port.name) === port.qtType ? `inputs.value(${key})`
      : `QVariant::fromValue(${port.qtType === "QVariant" ? "QString" : port.qtType}{})`;
    return `        outputs.insert(${key}, ${value});\n`;
  });
  return `    virtual Outputs execute(const Inputs &inputs) = 0;

protected:
    static Outputs defaultOutputs(const Inputs &inputs) {
        Q_UNUSED(inputs);
        Outputs outputs;
${values.join("")}        return outputs;
    }
`;
}

function contract(step: QtExecutionStepIR): string {
  const { baseClass, className, factoryName } = step;
  const logic = step.kind === "LogicModule";
  return `#pragma once
#include "contracts/types.h"
#include <${baseClass}>
#include <memory>

namespace Blueprint_Runtime {
class ${className} : public ${baseClass} {
public:
    explicit ${className}(${baseClass} *parent = nullptr) : ${baseClass}(parent) {}
    static QString title() { return ${text(step.name)}; }
${logic ? defaultOutputs(step) : ""}};

std::unique_ptr<${className}> ${factoryName}(${logic ? "" : "const Inputs &inputs, "}${baseClass} *parent = nullptr);
}
`;
}

function implementation(step: QtExecutionStepIR): string {
  const { className, factoryName } = step;
  const header = `#include "modules/${step.nodeId}/contract.h"\n`;
  if (step.kind === "LogicModule") return header + `
namespace Blueprint_Runtime {
namespace {
class Implementation final : public ${className} {
public:
    using ${className}::${className};
    Outputs execute(const Inputs &inputs) override {
        // Replace these defaults with your module's behavior.
        return defaultOutputs(inputs);
    }
};
}

std::unique_ptr<${className}> ${factoryName}(QObject *parent) {
    return std::make_unique<Implementation>(parent);
}
}
`;
  return header + `#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QVBoxLayout>

namespace Blueprint_Runtime {
std::unique_ptr<${className}> ${factoryName}(const Inputs &inputs, QWidget *parent) {
    auto page = std::make_unique<${className}>(parent);
    page->setWindowTitle(page->title());
    auto *layout = new QVBoxLayout(page.get());
    auto *label = new QLabel(page.get());
    label->setTextFormat(Qt::PlainText);
    label->setText(page->title());
    layout->addWidget(label);
    // Replace this input preview with your page.
    auto *preview = new QPlainTextEdit(page.get());
    preview->setReadOnly(true);
    preview->setPlainText(QString::fromUtf8(QJsonDocument::fromVariant(inputs).toJson()));
    layout->addWidget(preview);
    return page;
}
}
`;
}

// The adapter admits only direct-predecessor bindings with identical names
// and types. A module may see exactly its declared inputs, not the full map.
function invoke(step: QtExecutionStepIR): string {
  const bindings = step.inputBindings.map(binding => {
    const key = text(binding.name);
    return `        inputs.insert(${key}, previous.value(${key}));\n`;
  });
  const expected = step.outputs.map(port => `{${text(port.name)}, ${port.qtMetaType}}`);
  const call = step.kind === "UiPage" ? `        page = ${step.factoryName}(inputs, nullptr);
        if (!page) throw std::runtime_error("${step.nodeId}: null page");
` : `        auto module = ${step.factoryName}(nullptr);
        if (!module) throw std::runtime_error("${step.nodeId}: null module");
        previous = module->execute(inputs);
        checkOutputs(previous, {${expected.join(", ")}}, "${step.nodeId}");
`;
  return `    {
        Inputs inputs;
${bindings.join("")}${call}    }
`;
}

function main(ir: QtTargetIR): string {
  const { executionSteps, hasUiPage } = ir.body;
  const app = hasUiPage ? "QApplication" : "QCoreApplication";
  const headers = executionSteps.map(s => `#include "modules/${s.nodeId}/contract.h"\n`);
  return `#include "contracts/types.h"
${headers.join("")}#include <${app}>
#include <QDebug>
#include <initializer_list>
#include <stdexcept>
#include <string>

using namespace Blueprint_Runtime;

struct Port { QString name; int type; };
static void checkOutputs(const Outputs &values, std::initializer_list<Port> ports, const std::string &node) {
    if (values.size() != qsizetype(ports.size()))
        throw std::runtime_error(node + ": output count mismatch");
    for (const auto &port : ports) {
        const auto value = values.constFind(port.name);
        if (value == values.cend() || !value->isValid() ||
            (port.type != QMetaType::UnknownType && value->metaType().id() != port.type))
            throw std::runtime_error(node + ": missing or mistyped output " + port.name.toStdString());
    }
}

int main(int argc, char **argv) try {
    ${app} app(argc, argv);
    Outputs previous;
${hasUiPage ? "    std::unique_ptr<QWidget> page;\n" : ""}${executionSteps.map(invoke).join("")}${hasUiPage ? `    if (app.arguments().contains(QStringLiteral("--qbg-smoke-test"))) return 0;
    page->setAttribute(Qt::WA_DeleteOnClose, false);
    page->show();
    return app.exec();` : "    return 0;"}
} catch (const std::exception &error) {
    qCritical() << error.what();
    return 1;
} catch (...) {
    qCritical() << "Unexpected module exception";
    return 1;
}
`;
}

function cmake(sources: readonly string[]): string {
  // Explicit files exclude user experiments or modules removed from the flow.
  return `cmake_minimum_required(VERSION 3.22)
project(GeneratedBlueprint LANGUAGES CXX)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
set(CMAKE_AUTOMOC ON)
add_executable(generated_app
    ${sources.join("\n    ")}
)
target_compile_features(generated_app PRIVATE cxx_std_17)
target_include_directories(generated_app PRIVATE src)
target_link_libraries(generated_app PRIVATE Qt6::Widgets)
include(CTest)
if(BUILD_TESTING)
    add_test(NAME blueprint_runtime COMMAND generated_app --qbg-smoke-test)
    set_tests_properties(blueprint_runtime PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
endif()
`;
}

export function renderQt(ir: QtTargetIR): Artifact[] {
  const files: Artifact[] = [
    { path: "src/contracts/qt-target-ir.json", content: JSON.stringify(ir, null, 2) + "\n", protected: false },
    { path: "src/contracts/types.h", content: types, protected: false },
    { path: "src/main.cpp", content: main(ir), protected: false },
  ];
  for (const step of ir.body.executionSteps) {
    const name = step.kind === "LogicModule" ? "logic.cpp" : "page.cpp";
    files.push({ path: step.contractHeaderPath, content: contract(step), protected: false });
    files.push({ path: `src/modules/${step.nodeId}/implementation/${name}`, content: implementation(step), protected: true });
  }
  const sources = files.filter(f => f.path.endsWith(".cpp")).map(f => f.path);
  files.push({ path: "CMakeLists.txt", content: cmake(sources), protected: false });
  return files;
}
