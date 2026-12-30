#pragma once

#include "game/patterns.h"

namespace bsi_ds::hooks {

// Shared by the menu reader and read-only scene probes for build 26635214.
template<class Metadata>
struct StructLayout {
    using Ptr = const void*;
    Ptr property = nullptr, type = nullptr;
    uint32_t stride = 0;
    // In this build the property-specific payload follows UProperty.
    // Validate the inner type, name and stride before indexing any array.
    bool Resolve(Ptr field, const char* name, bool array) {
        if (!field) return false;
        if (property == field) return type != nullptr;
        *this = {};
        Ptr element = field, target = nullptr;
        if (array && (!patterns::ReadField(field,0x58,element) ||
                      !Metadata::Is(element,"StructProperty"))) return false;
        if (!patterns::ReadField(element,0x58,target) || !Metadata::Is(target,"ScriptStruct") ||
            !Metadata::Named(target,name) || !patterns::ReadField(element,0x30,stride) ||
            stride < 4 || stride > 2048 || (stride & 3)) return false;
        property = field;
        type = target;
        return true;
    }
    bool Fits(uint32_t off, unsigned bytes = 4) const {
        return off < stride && bytes <= stride-off;
    }
};
} // namespace bsi_ds::hooks
