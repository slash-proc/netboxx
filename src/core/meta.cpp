#include "core/meta.hpp"

namespace nbx {

const Model* find_model(string_view key) {
    for (const App& app : apps())
        if (key.starts_with(app.name))
            for (const Model& model : app.models)
                if (model.key == key) return &model;
    return nullptr;
}

const Field* find_field(const Model& model, string_view name) {
    for (const Field& field : model.fields)
        if (field.name == name) return &field;
    return nullptr;
}

}  // namespace nbx
