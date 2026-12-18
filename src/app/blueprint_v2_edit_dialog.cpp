#include "app/blueprint_v2_edit_dialog.h"
#include "app/blueprint_v2_history.h"
#include <QFormLayout>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QJsonDocument>

BlueprintV2EditDialog::BlueprintV2EditDialog(const QJsonObject &targets,int sourceIndex,const QJsonObject &baseline,const QJsonArray &pending,QWidget *parent):QDialog(parent),m_pending(pending) {
    setObjectName("v2EditValuesDialog");setWindowTitle(tr("Edit properties"));auto *form=new QFormLayout(this);
    auto *note=new QLabel(tr("Only declared fields are editable. Property values are JSON scalar literals, for example: \"text\", true, 12, null. Preview does not save."),this);note->setWordWrap(true);form->addRow(note);
    const bool pureScalar = BlueprintV2History::lastTopologyIndex(m_pending) < 0;
    auto add=[&](const QString &label,const QString &name,const QString &value,const QString &original,bool hasOriginal,QJsonObject target,bool literal){
        auto *edit=new QLineEdit(value,this);edit->setObjectName(name);form->addRow(label,edit);
        m_fields.append({edit,std::move(target),value,original,hasOriginal,literal});
    };
    const bool hasBaselineProjectName = pureScalar && baseline.value("projectName").isString();
    add(tr("Project name"),"v2ProjectNameEdit",targets["projectName"].toString(),baseline["projectName"].toString(),hasBaselineProjectName,{{"kind","project-name"}},false);
    QJsonObject baseNode;
    if (pureScalar && sourceIndex >= 0) {
        for(auto n:baseline["nodes"].toArray()) {
            const auto candidate = n.toObject();
            int baseSourceIndex = -1;
            if (BlueprintV2History::validNonNegativeIndex(candidate.value("sourceIndex"), baseSourceIndex) && baseSourceIndex == sourceIndex) {
                baseNode = candidate;
                break;
            }
        }
    }
    if (sourceIndex >= 0) {
        for(auto value:targets["nodes"].toArray()) {
            auto node=value.toObject();
            int nodeSourceIndex = -1;
            if (!BlueprintV2History::validNonNegativeIndex(node.value("sourceIndex"), nodeSourceIndex) || nodeSourceIndex != sourceIndex) continue;
            int row=0;
            for(auto p:node["properties"].toArray()) {
                auto property=p.toObject();
                if (!property.value("property").isString() || property.value("property").toString().isEmpty()
                    || !property.value("valueLiteral").isString()) continue;
                const QString propName = property.value("property").toString();
                QString original;
                bool hasOriginal=false;
                if (pureScalar) {
                    for(auto q:baseNode["properties"].toArray()) {
                        const auto baseProp = q.toObject();
                        if(baseProp.value("property").toString()==propName && baseProp.value("valueLiteral").isString()){
                            original=baseProp.value("valueLiteral").toString();
                            hasOriginal=true;
                            break;
                        }
                    }
                }
                add(tr("Property %1 (JSON scalar)").arg(propName),QString("v2Property_%1").arg(row++),property.value("valueLiteral").toString(),original,hasOriginal,{{"kind","node-property"},{"sourceIndex",nodeSourceIndex},{"property",propName}},true);
            }
            for(auto p:node["ports"].toArray()) {
                auto port=p.toObject();
                int portIndex = -1;
                if (!BlueprintV2History::validNonNegativeIndex(port.value("portIndex"), portIndex)
                    || !port.value("portId").isString() || port.value("portId").toString().isEmpty()
                    || !port.value("value").isString()) continue;
                const QString portId = port.value("portId").toString();
                QString original;
                bool hasOriginal=false;
                if (pureScalar) {
                    for(auto q:baseNode["ports"].toArray()) {
                        const auto basePort = q.toObject();
                        int basePortIndex = -1;
                        if(BlueprintV2History::validNonNegativeIndex(basePort.value("portIndex"), basePortIndex)
                           && basePortIndex==portIndex && basePort.value("portId").toString()==portId
                           && basePort.value("value").isString()){
                            original=basePort.value("value").toString();
                            hasOriginal=true;
                            break;
                        }
                    }
                }
                add(tr("Port %1 display name").arg(portId),QString("v2Port_%1").arg(portIndex),port.value("value").toString(),original,hasOriginal,{{"kind","port-name"},{"sourceIndex",nodeSourceIndex},{"portIndex",portIndex},{"portId",portId}},false);
            }
        }
    }
    m_error=new QLabel(this);m_error->setObjectName("v2EditError");m_error->setWordWrap(true);m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);form->addRow(m_error);
    auto *buttons=new QDialogButtonBox(this);m_apply=buttons->addButton(tr("Apply preview (not saved)"),QDialogButtonBox::ActionRole);m_apply->setObjectName("v2ApplyPreviewButton");buttons->addButton(tr("Cancel"),QDialogButtonBox::RejectRole);form->addRow(buttons);
    connect(m_apply,&QPushButton::clicked,this,&BlueprintV2EditDialog::previewRequested);connect(buttons,&QDialogButtonBox::rejected,this,&BlueprintV2EditDialog::reject);resize(640,300);
}

QJsonArray BlueprintV2EditDialog::deltaEdits() const {
    QJsonArray delta;
    for(const auto &field:m_fields) {
        const auto value=field.input->text();
        if(field.literal?BlueprintV2History::sameJsonScalarLiteral(value,field.current):value==field.current)continue;
        auto edit=field.target;edit[field.literal?"valueLiteral":"value"]=value;delta.append(edit);
    }
    return delta;
}

QJsonArray BlueprintV2EditDialog::edits() const {
    if (BlueprintV2History::lastTopologyIndex(m_pending) >= 0) {
        return BlueprintV2History::appendEdits(m_pending, deltaEdits(), {});
    }
    QJsonArray batch=m_pending;
    for(const auto &field:m_fields) {
        const QString targetKey = BlueprintV2History::scalarEditKey(field.target);
        QJsonArray next;
        for(auto edit:batch)if(BlueprintV2History::scalarEditKey(edit.toObject())!=targetKey)next.append(edit);
        batch=next;
        const auto value=field.input->text();
        if(field.hasOriginal && (field.literal?BlueprintV2History::sameJsonScalarLiteral(value,field.original):value==field.original))continue;
        auto edit=field.target;edit[field.literal?"valueLiteral":"value"]=value;batch.append(edit);
    }
    return batch;
}

void BlueprintV2EditDialog::setPending(bool pending) {m_busy=pending;m_apply->setEnabled(!pending);for(auto &field:m_fields)field.input->setEnabled(!pending);m_error->setText(pending?tr("Validating preview…"):QString());}
void BlueprintV2EditDialog::showError(const QString &error) {setPending(false);m_error->setText(error);}
void BlueprintV2EditDialog::reject() {if(!m_busy)QDialog::reject();}
