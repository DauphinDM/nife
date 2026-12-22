#pragma once

#include "frontend/ast.h"

#include <string_view>

namespace nife {

struct BuiltinParam {
    Type type;
    Mode mode = Mode::Value;
};

struct Builtin {
    std::string_view name;
    Type result;
    std::vector<BuiltinParam> params;
    bool requiresUnsafe = false;
};

inline const Builtin* findBuiltin(std::string_view name) {
    static const Builtin functions[] = {
        {"Buffer.SizeOf", Type::I32, {}},
        {"Buffer.AlignOf", Type::I32, {}},
        {"Buffer.Load", Type::Error, {{Type::Buffer, Mode::In}, {Type::I32}}, true},
        {"Buffer.Store", Type::Void, {{Type::Buffer, Mode::Ref}, {Type::I32}, {Type::Error}}, true},
        {"Buffer.New", Type::Buffer, {{Type::I32}}},
        {"Buffer.NewUninitialized", Type::Buffer, {{Type::I32}}, true},
        {"Buffer.Length", Type::I32, {{Type::Buffer, Mode::In}}},
        {"Buffer.Adler32", Type::U32, {{Type::Buffer, Mode::In}}},
        {"Buffer.Variance32", Type::Bool, {{Type::Buffer, Mode::In}, {Type::F64, Mode::Ref}}},
        {"Buffer.MinMax32", Type::Bool, {{Type::Buffer, Mode::In}, {Type::I32, Mode::Ref}, {Type::I32, Mode::Ref}}},
        {"Buffer.Mean32", Type::Bool, {{Type::Buffer, Mode::In}, {Type::F64, Mode::Ref}}},
        {"Buffer.SkipJsonSpace", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::I32}}},
        {"Buffer.JsonStringEnd", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::I32}}},
        {"Buffer.SkipSpace", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::I32}}},
        {"Buffer.TrimEndSpace", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::I32}}},
        {"Buffer.Pointer", Type::U64, {{Type::Buffer, Mode::In}}},
        {"Buffer.ReadByte", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Buffer.Read32", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Buffer.WriteByte", Type::Void, {{Type::Buffer, Mode::Ref}, {Type::I32}, {Type::I32}}},
        {"Buffer.Write32", Type::Void, {{Type::Buffer, Mode::Ref}, {Type::I32}, {Type::I32}}},
        {"Str.Length", Type::I32, {{Type::Str}}},
        {"Str.ByteAt", Type::I32, {{Type::Str}, {Type::I32}}},
        {"Str.LastByte", Type::I32, {{Type::Str}, {Type::I32}, {Type::I32}, {Type::I32}, {Type::I32}}},
        {"Str.LastNotByte", Type::I32, {{Type::Str}, {Type::I32}, {Type::I32}, {Type::I32}, {Type::I32}}},
        {"Str.ToBuffer", Type::Buffer, {{Type::Str}}},
        {"Str.StartsWith", Type::Bool, {{Type::Str}, {Type::Str}}},
        {"Str.EqualIgnoreCase", Type::Bool, {{Type::Str}, {Type::Str}}},
        {"Str.EndsWith", Type::Bool, {{Type::Str}, {Type::Str}}},
        {"Str.Find", Type::I32, {{Type::Str}, {Type::Str}, {Type::I32}}},
        {"Str.ParseI64", Type::Bool, {{Type::Str}, {Type::I64, Mode::Ref}}},
        {"Buffer.Find", Type::I32, {{Type::Buffer, Mode::In}, {Type::Str}, {Type::I32}}},
        {"Buffer.AsciiEnd", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Buffer.IsHex", Type::Bool, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Buffer.IsBase64", Type::Bool, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Buffer.Base64Decode", Type::I32, {{Type::Buffer, Mode::In}, {Type::Buffer, Mode::Ref}}},
        {"Buffer.HexDecode", Type::I32, {{Type::Buffer, Mode::In}, {Type::Buffer, Mode::Ref}}},
        {"Buffer.Base64Encode", Type::Bool, {{Type::Buffer, Mode::In}, {Type::Buffer, Mode::Ref}}},
        {"Buffer.HexEncode", Type::Bool, {{Type::Buffer, Mode::In}, {Type::Buffer, Mode::Ref}}},
        {"Buffer.Compare", Type::I32, {{Type::Buffer, Mode::In}, {Type::Buffer, Mode::In}}},
        {"Buffer.Copy", Type::Bool, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::Buffer, Mode::Ref}, {Type::I32}, {Type::I32}}},
        {"Buffer.Move", Type::Bool, {{Type::Buffer, Mode::Ref}, {Type::I32}, {Type::I32}, {Type::I32}}},
        {"Buffer.CsvCount", Type::I32, {{Type::Buffer, Mode::In}}},
        {"Buffer.CsvField", Type::I32, {{Type::Buffer, Mode::In}, {Type::I32}, {Type::Buffer, Mode::Ref}}},
        {"Console.Read", Type::I32, {{Type::Buffer, Mode::Ref}}},
        {"Console.WriteBytes", Type::Bool, {{Type::Buffer, Mode::In}, {Type::I32}}},
        {"Console.Error", Type::Void, {{Type::Str}}},
        {"U32.Bswap", Type::U32, {{Type::U32}}},
        {"U64.Bswap", Type::U64, {{Type::U64}}},
        {"F32.Bits", Type::U32, {{Type::F32}}},
        {"F32.FromBits", Type::F32, {{Type::U32}}},
        {"F64.Abs", Type::F64, {{Type::F64}}},
        {"F64.Bits", Type::U64, {{Type::F64}}},
        {"F64.FromBits", Type::F64, {{Type::U64}}},
        {"F64.Sqrt", Type::F64, {{Type::F64}}},
        {"File.Write", Type::Bool, {{Type::Str}, {Type::Buffer, Mode::In}, {Type::I32}}},
        {"File.Read", Type::I32, {{Type::Str}, {Type::Buffer, Mode::Ref}}},
        {"Args.Count", Type::I32, {}},
        {"Args.Get", Type::Str, {{Type::I32}}},
    };
    for (const Builtin& fn : functions) {
        if (fn.name == name) return &fn;
    }
    return nullptr;
}

}
