// yeet_foundation_reflect.h — Yeet Standard Library: Yeet.Foundation.Reflect
// Yeet usage: import Yeet.Foundation.Reflect: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Reflect. Compiles on its own after yeet_core.h.
//
// Read-only runtime reflection. A class declared `<Reflectable>` gets a
// codegen-emitted field table (name + declared type + value), exposed through
// a Mirror:
//
//     Mirror m = [Mirror reflecting:obj];
//     m.typeName               // the class name
//     [m fieldCount]           // number of reflected fields
//     [m nameAt:0]             // field name by index
//     [m typeAt:0]             // declared field type by index
//     [m intForField:"age"]    // typed read by name (0 / "" / false / null Mirror on miss)
//     [m mirrorForField:"home"]// a Mirror over a nested <Reflectable> field
//
// Reads are non-destructive snapshots taken at `reflecting:` time. There is no
// write path and no method invocation.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include <string>
#include <vector>
#include <memory>
#include <cstdint>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). Both Mirror factories always
// construct a Mirror (an EMPTY one for a nil/absent object, never nil), so both are NonNull.
#if defined(YEET_GENERATING)
  #define YEET_API    [[clang::annotate("yeet:api")]]
  #define YEET_PROP   [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_PROP
#endif

namespace Yeet::Foundation::Reflect {

// ---- Module: Reflect ----

class Reflectable;
using ReflectablePtr = ::std::shared_ptr<Reflectable>;

// One reflected field: its name, its declared Yeet type (e.g. "Int", "String?",
// "Addr"), and its value held in the slot matching `kind`.
struct ReflectField {
    enum class Kind { Null, Int, Float, Bool, String, Object };
    ::std::string name;
    ::std::string type;
    Kind kind = Kind::Null;
    int64_t i = 0;
    double f = 0.0;
    bool b = false;
    ::std::string s;
    ReflectablePtr obj;
};

// Base of every `<Reflectable>` class. The codegen overrides both methods.
class Reflectable {
public:
    virtual ~Reflectable() = default;
    virtual ::std::string _typeName() const { return ::std::string(); }
    virtual ::std::vector<ReflectField> _reflectFields() const { return {}; }
};

class Mirror;
using MirrorPtr = ::std::shared_ptr<Mirror>;

/// @lane record
class Mirror {
public:
    ::std::string _type;
    ::std::vector<ReflectField> _fields;

    /// Take a read-only reflection snapshot of a Reflectable object; an empty Mirror for a nil object.
    YEET_API static ::Yeet::Core::NonNull<Mirror> reflecting(const ReflectablePtr& obj) {
        auto m = ::std::make_shared<Mirror>();
        if (obj) {
            m->_type = obj->_typeName();
            m->_fields = obj->_reflectFields();
        }
        return m;
    }

    /// The reflected object's class name.
    /// @query
    YEET_API ::std::string typeName() const { return _type; }
    /// The number of reflected fields.
    YEET_API int64_t fieldCount() const { return static_cast<int64_t>(_fields.size()); }

    /// The name of the field at the given index, or "" if the index is out of range.
    YEET_API ::std::string nameAt(int64_t idx) const {
        if (idx < 0 || idx >= static_cast<int64_t>(_fields.size())) return ::std::string();
        return _fields[static_cast<size_t>(idx)].name;
    }
    /// The declared Yeet type of the field at the given index, or "" if out of range.
    YEET_API ::std::string typeAt(int64_t idx) const {
        if (idx < 0 || idx >= static_cast<int64_t>(_fields.size())) return ::std::string();
        return _fields[static_cast<size_t>(idx)].type;
    }

    const ReflectField* _find(const ::std::string& name) const {
        for (const auto& fld : _fields) {
            if (fld.name == name) return &fld;
        }
        return nullptr;
    }

    /// Whether a field of the given name exists.
    YEET_API bool hasField(const ::std::string& name) const { return _find(name) != nullptr; }

    /// The declared Yeet type of the named field, or "" if it is absent.
    YEET_API ::std::string typeForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return p ? p->type : ::std::string();
    }

    /// Whether the named field is absent, or is a nullable field currently holding null.
    YEET_API bool isNullField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return p ? (p->kind == ReflectField::Kind::Null) : true;
    }

    /// Whether the named field holds a nested reflectable object.
    YEET_API bool isObjectField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return p && p->kind == ReflectField::Kind::Object;
    }

    /// The named field's value as an Int (0 if it is absent or not an Int).
    YEET_API int64_t intForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return (p && p->kind == ReflectField::Kind::Int) ? p->i : static_cast<int64_t>(0);
    }
    /// The named field's value as a Float (0.0 if it is absent or not a Float).
    YEET_API double floatForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return (p && p->kind == ReflectField::Kind::Float) ? p->f : 0.0;
    }
    /// The named field's value as a Bool (false if it is absent or not a Bool).
    YEET_API bool boolForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return (p && p->kind == ReflectField::Kind::Bool) ? p->b : false;
    }
    /// The named field's value as a String ("" if it is absent or not a String).
    YEET_API ::std::string stringForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        return (p && p->kind == ReflectField::Kind::String) ? p->s : ::std::string();
    }

    /// A Mirror over the named nested reflectable field; an empty Mirror if it is absent, null, or not an object.
    YEET_API ::Yeet::Core::NonNull<Mirror> mirrorForField(const ::std::string& name) const {
        const ReflectField* p = _find(name);
        if (p && p->kind == ReflectField::Kind::Object && p->obj) {
            return Mirror::reflecting(p->obj);
        }
        return ::std::make_shared<Mirror>();
    }
};

}  // namespace Yeet::Foundation::Reflect

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_PROP
