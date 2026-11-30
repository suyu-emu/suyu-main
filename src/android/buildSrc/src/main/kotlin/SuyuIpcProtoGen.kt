// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ProtoGen: generates the suyu multiprocess IPC bindings (Kotlin client/
// dispatcher and C++ backend binder/dispatch/converters) from the protoc-
// produced FileDescriptorSet of suyu_ipc.proto. Compiled via buildSrc and
// driven by the generateIpcApi task registered in app/build.gradle.kts.

import com.google.protobuf.DescriptorProtos
import java.io.File
import org.gradle.api.DefaultTask
import org.gradle.api.file.ConfigurableFileCollection
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.tasks.InputFiles
import org.gradle.api.tasks.OutputDirectory
import org.gradle.api.tasks.TaskAction

// ---------------------------------------------------------------------------
// suyu_ipc.proto code generator, referenced by app/build.gradle.kts.
//
// suyu_ipc.proto is the single source of truth for the multiprocess Android
// IPC layer. protoc (via the official protobuf-gradle-plugin, see the
// `protobuf` block below) parses it and emits a FileDescriptorSet, which the
// ProtoGen object below consumes to emit:
//   Kotlin: BackendApi.kt, FrontendDispatcher.kt (app process)
//   C++:    binder.h, backend_dispatch.{h,cpp}, ipc_converters.{h,cpp},
//           frontend_client.h (backend process, consumed via CMake)
// Outputs are build artifacts and must never be checked in.
// ---------------------------------------------------------------------------

private object ProtoGen {

    private val CPP_SCALAR = mapOf(
        "void" to "void", "boolean" to "bool", "int" to "int32_t", "long" to "int64_t",
        "float" to "float", "double" to "double", "String" to "std::string",
        "byte" to "int8_t", "char" to "char16_t"
    )

    private val KT_SCALAR = mapOf(
        "void" to "Unit", "boolean" to "Boolean", "int" to "Int", "long" to "Long",
        "float" to "Float", "double" to "Double", "String" to "String",
        "byte" to "Byte", "char" to "Int"
    )

    // proto message name -> (C++ native type, Kotlin model type)
    private val STRUCT_MAP = linkedMapOf(
        "GameDir" to Pair("AndroidSettings::GameDir", "GameDir"),
        "OverlayControlData" to Pair("AndroidSettings::OverlayControlData", "OverlayControlData"),
        "PlayerInput" to Pair("Settings::PlayerInput", "PlayerInput"),
        "Patch" to Pair("NativePatch", "Patch"),
        "KeyboardConfig" to Pair("NativeKeyboardConfig", "KeyboardConfig"),
        "KeyboardData" to Pair("NativeKeyboardData", "KeyboardData")
    )

    private val ENUMS = setOf(
        "ControllerType",
        "PatchType",
        "NativeButton",
        "NativeAnalog",
        "NativeTrigger",
        "DirectoryType",
        "KeyCode",
        "SwkbdResult"
    )

    private val CONVERTER_TYPES = linkedMapOf(
        "GameDir" to "AndroidSettings::GameDir",
        "OverlayControlData" to "AndroidSettings::OverlayControlData",
        "PlayerInput" to "Settings::PlayerInput",
        "Patch" to "NativePatch",
        "KeyboardConfig" to "NativeKeyboardConfig",
        "KeyboardData" to "NativeKeyboardData"
    )

    // (message, field) -> precise IPC type, for semantics proto3 cannot carry:
    // byte/char argument widths and fixed-size PlayerInput[10] arrays.
    private val FIELD_OVERRIDES = mapOf(
        Pair("NativeConfig_getByteReply", "value") to "byte",
        Pair("NativeConfig_setByteRequest", "value") to "byte",
        Pair("NativeConfig_getShortReply", "value") to "char",
        Pair("NativeConfig_setShortRequest", "value") to "char",
        Pair("NativeConfig_getInputSettingsReply", "value") to "PlayerInput[N]",
        Pair("NativeConfig_setInputSettingsRequest", "value") to "PlayerInput[N]",
        Pair("KeyboardConfig", "left_optional_symbol_key") to "char",
        Pair("KeyboardConfig", "right_optional_symbol_key") to "char"
    )

    private const val GEN_NOTE =
        "// Generated from suyu_ipc.proto by the ProtoGen task in app/build.gradle.kts. " +
            "Do not edit by hand."
    private const val GEN_NOTE_CPP = GEN_NOTE
    private const val GEN_NOTE_KT = GEN_NOTE

    // ------------------------------------------------------------------
    // proto parsing
    // ------------------------------------------------------------------

    private class ProtoModel(
        val messages: LinkedHashMap<String, List<Triple<String, Boolean, String>>>,
        val backendMethods: List<String>,
        val frontendMethods: List<String>
    )

    // protoc scalar types accepted by the model; anything else must be a
    // message or enum reference (uint32/fixed32/etc. are rejected on purpose).
    private val SCALAR_PROTO_TYPES = mapOf(
        "TYPE_DOUBLE" to "double",
        "TYPE_FLOAT" to "float",
        "TYPE_INT64" to "int64",
        "TYPE_INT32" to "int32",
        "TYPE_BOOL" to "bool",
        "TYPE_STRING" to "string",
        "TYPE_BYTES" to "bytes"
    )

    /**
     * Parses the FileDescriptorSet emitted by protoc (the official parser)
     * instead of scraping the .proto text with regex. Falls back to the next
     * descriptor set until suyu_ipc.proto is found.
     */
    private fun parseProto(descriptorSets: List<File>): ProtoModel {
        for (setFile in descriptorSets) {
            if (!setFile.isFile) continue
            val set = DescriptorProtos.FileDescriptorSet.parseFrom(setFile.readBytes())
            val file = set.fileList.firstOrNull { it.name == "suyu_ipc.proto" } ?: continue
            return toModel(file)
        }
        error("suyu_ipc.proto not found in descriptor sets: $descriptorSets")
    }

    private fun toModel(file: DescriptorProtos.FileDescriptorProto): ProtoModel {
        val messages = LinkedHashMap<String, List<Triple<String, Boolean, String>>>()
        for (msg in file.messageTypeList) {
            messages[msg.name] = msg.fieldList.map { field ->
                Triple(fieldType(field), field.label.name == "LABEL_REPEATED", field.name)
            }
        }
        val backend = mutableListOf<String>()
        val frontend = mutableListOf<String>()
        for (enum in file.enumTypeList) {
            val names = enum.valueList.filter { it.number != 0 }.map { it.name }
            when (enum.name) {
                "BackendMethod" -> backend.addAll(names)
                "FrontendMethod" -> frontend.addAll(names)
            }
        }
        return ProtoModel(messages, backend, frontend)
    }

    private fun fieldType(field: DescriptorProtos.FieldDescriptorProto): String {
        val name = field.type.name
        SCALAR_PROTO_TYPES[name]?.let { return it }
        if (name == "TYPE_MESSAGE" || name == "TYPE_ENUM") {
            return field.typeName.substringAfterLast('.')
        }
        error("unsupported proto field type $name (${field.name})")
    }

    // ------------------------------------------------------------------
    // shared model
    // ------------------------------------------------------------------

    private class Method(val ret: String, val name: String, val args: List<Pair<String, String>>)

    /** (proto type, repeated) -> normalized IPC type used by the emitters. */
    private fun modelType(
        ftype: String,
        repeated: Boolean,
        msgName: String,
        fname: String
    ): String {
        FIELD_OVERRIDES[Pair(msgName, fname)]?.let { return it }
        if (ftype == "bytes") return "byte[]"
        val base = when (ftype) {
            "bool" -> "boolean"
            "int32" -> "int"
            "int64" -> "long"
            "float" -> "float"
            "double" -> "double"
            "string" -> "String"
            else -> ftype // enum or struct message reference
        }
        return if (repeated) "$base[]" else base
    }

    private fun buildMethods(
        methodNames: List<String>,
        messages: Map<String, List<Triple<String, Boolean, String>>>
    ): List<Method> {
        return methodNames.map { name ->
            val req = messages[name + "Request"].orEmpty()
            val rep = messages[name + "Reply"].orEmpty()
            val args = req.map { (t, r, f) -> modelType(t, r, name + "Request", f) to f }
            val ret = if (rep.isEmpty()) {
                "void"
            } else {
                val (t, r, f) = rep.first()
                modelType(t, r, name + "Reply", f)
            }
            Method(ret, name, args)
        }
    }

    // ------------------------------------------------------------------
    // naming helpers
    // ------------------------------------------------------------------

    /** Java/Kotlin accessor style: upper-case the first letter of each
     *  underscore-separated word, preserving intra-word camelCase. */
    private fun upperCamel(name: String): String =
        name.split('_').joinToString("") { it[0].uppercaseChar() + it.substring(1) }

    /** C++ protobuf lower-cases the entire field name. */
    private fun cppAcc(name: String): String = name.lowercase()

    /** IPC type -> C++ type (native structs). */
    private fun cppType(atype: String): String {
        if (atype.endsWith("[]")) {
            val base = atype.dropLast(2)
            STRUCT_MAP[base]?.let { return "std::vector<${it.first}>" }
            return when (base) {
                "byte" -> "std::vector<uint8_t>"
                "int" -> "std::vector<int32_t>"
                "String" -> "std::vector<std::string>"
                "boolean" -> "std::vector<bool>"
                "double" -> "std::vector<double>"
                else -> throw IllegalArgumentException("no cpp vector type for $base")
            }
        }
        if (atype.endsWith("[N]")) {
            val base = atype.dropLast(3)
            return "std::array<${STRUCT_MAP.getValue(base).first}, 10>"
        }
        STRUCT_MAP[atype]?.let { return it.first }
        if (atype in ENUMS) return "int32_t"
        return CPP_SCALAR.getValue(atype)
    }

    /** IPC type -> Kotlin type (app-facing wrapper). */
    private fun ktType(atype: String): String {
        if (atype.endsWith("[]")) {
            val base = atype.dropLast(2)
            STRUCT_MAP[base]?.let { return "Array<${it.second}>" }
            return when (base) {
                "byte" -> "ByteArray"
                "int" -> "IntArray"
                "boolean" -> "BooleanArray"
                "double" -> "DoubleArray"
                "String" -> "Array<String>"
                else -> throw IllegalArgumentException("no kt array type for $base")
            }
        }
        if (atype.endsWith("[N]")) {
            val base = atype.dropLast(3)
            return "Array<${STRUCT_MAP.getValue(base).second}>"
        }
        STRUCT_MAP[atype]?.let { return it.second }
        if (atype in ENUMS) return atype
        return KT_SCALAR.getValue(atype)
    }

    private fun baseOf(atype: String): String =
        if (atype.endsWith("[]")) atype.dropLast(2) else atype.dropLast(3)

    private fun isArray(atype: String): Boolean = atype.endsWith("[]") || atype.endsWith("[N]")

    private fun isStructNative(cpp: String): Boolean = CONVERTER_TYPES.values.any { it == cpp }

    // ------------------------------------------------------------------
    // C++ emitters
    // ------------------------------------------------------------------

    private fun emitBinderH(methods: List<Method>): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_CPP)
        out.add("")
        out.add("#pragma once")
        out.add("")
        out.add("#include <array>")
        out.add("#include <cstdint>")
        out.add("#include <string>")
        out.add("#include <vector>")
        out.add("")
        out.add("#include \"android_settings.h\"")
        out.add("#include \"common/settings_input.h\"")
        out.add("#include \"native_types.h\"")
        out.add("")
        out.add("// Pure implementation holder for the emulator core. The multiprocess")
        out.add("// dispatch layer (backend_dispatch.cpp) routes decoded protobuf requests")
        out.add("// to these methods and encodes the replies.")
        out.add("class Binder")
        out.add("{")
        out.add("public:")
        out.add("    static Binder& Instance() {")
        out.add("        static Binder instance;")
        out.add("        return instance;")
        out.add("    }")
        out.add("")
        for (m in methods) {
            val params = m.args.map { (atype, aname) ->
                var ct = cppType(atype)
                ct = when {
                    ct == "std::string" -> "const std::string&"
                    ct.startsWith("std::vector") || ct.startsWith("std::array") -> "const $ct&"
                    isStructNative(ct) -> "const $ct&"
                    else -> ct
                }
                "$ct $aname"
            }
            val retParam = if (m.ret == "void") null else "${cppType(m.ret)}* ret"
            val all = (params + listOfNotNull(retParam)).joinToString(", ")
            out.add("    void ${m.name}($all);")
        }
        out.add("};")
        return out.joinToString("\n")
    }

    private fun emitConvertersH(): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_CPP)
        out.add("")
        out.add("#pragma once")
        out.add("")
        out.add("#include <string>")
        out.add("")
        out.add("#include \"android_settings.h\"")
        out.add("#include \"common/settings_input.h\"")
        out.add("#include \"native_types.h\"")
        out.add("#include \"suyu_ipc.pb.h\"")
        out.add("")
        out.add("namespace IpcConverters {")
        for ((pname, native) in CONVERTER_TYPES) {
            out.add("void ToProto(const $native& in, suyu::ipc::$pname* out);")
            out.add("void FromProto(const suyu::ipc::$pname& in, $native* out);")
            out.add("")
        }
        out.add("} // namespace IpcConverters")
        return out.joinToString("\n")
    }

    /** expr converting a single field; direction 'to' (native->proto) or 'from'. */
    private fun fieldConverterExpr(ftype: String, fname: String, direction: String): String {
        val acc = cppAcc(fname)
        val base = if (isArray(ftype)) baseOf(ftype) else ftype
        return if (direction == "to") {
            when {
                isArray(ftype) && base in CONVERTER_TYPES ->
                    "for (const auto& e : in.$fname) ToProto(e, out->add_$acc());"
                isArray(ftype) ->
                    "for (const auto& e : in.$fname) out->add_$acc(e);"
                ftype in CONVERTER_TYPES ->
                    "ToProto(in.$fname, out->mutable_$acc());"
                ftype in ENUMS ->
                    "out->set_$acc(static_cast<suyu::ipc::$ftype>(in.$fname));"
                ftype == "byte" || ftype == "char" ->
                    "out->set_$acc(static_cast<int32_t>(in.$fname));"
                else -> "out->set_$acc(in.$fname);"
            }
        } else {
            when {
                isArray(ftype) && base in CONVERTER_TYPES ->
                    "for (const auto& e : in.$acc()) { out->$fname.emplace_back(); " +
                        "FromProto(e, &out->$fname.back()); }"
                isArray(ftype) ->
                    "for (size_t i = 0; i < static_cast<size_t>(in.${acc}_size()) && " +
                        "i < out->$fname.size(); ++i) " +
                        "out->$fname[i] = in.$acc(static_cast<int>(i));"
                ftype in CONVERTER_TYPES ->
                    "FromProto(in.$acc(), &out->$fname);"
                ftype in ENUMS || ftype == "byte" || ftype == "char" ->
                    "out->$fname = static_cast<decltype(out->$fname)>(in.$acc());"
                else -> "out->$fname = in.$acc();"
            }
        }
    }

    private fun emitConvertersCpp(parcelables: Map<String, List<Pair<String, String>>>): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_CPP)
        out.add("")
        out.add("#include \"ipc_converters.h\"")
        out.add("")
        out.add("namespace IpcConverters {")
        for ((pname, native) in CONVERTER_TYPES) {
            val fields = parcelables.getValue(pname)
            out.add("void ToProto(const $native& in, suyu::ipc::$pname* out) {")
            for ((ftype, fname) in fields) {
                out.add("    ${fieldConverterExpr(ftype, fname, "to")}")
            }
            out.add("}")
            out.add("")
            out.add("void FromProto(const suyu::ipc::$pname& in, $native* out) {")
            for ((ftype, fname) in fields) {
                out.add("    ${fieldConverterExpr(ftype, fname, "from")}")
            }
            out.add("}")
            out.add("")
        }
        out.add("} // namespace IpcConverters")
        return out.joinToString("\n")
    }

    /** statement pushing an arg into request message. */
    private fun cppArgToProto(atype: String, aname: String): String {
        val acc = cppAcc(aname)
        val base = if (isArray(atype)) baseOf(atype) else atype
        return when {
            atype == "byte[]" -> "req.set_$acc($aname.data(), $aname.size());"
            isArray(atype) && base in CONVERTER_TYPES ->
                "for (const auto& e : $aname) IpcConverters::ToProto(e, req.add_$acc());"
            isArray(atype) -> "for (const auto& e : $aname) req.add_$acc(e);"
            atype in CONVERTER_TYPES -> "IpcConverters::ToProto($aname, req.mutable_$acc());"
            atype in ENUMS -> "req.set_$acc(static_cast<suyu::ipc::$atype>($aname));"
            else -> "req.set_$acc($aname);"
        }
    }

    /** native ret -> reply.value (backend dispatch direction). */
    private fun cppRetToProto(atype: String): String? {
        if (atype == "void") return null
        val base = if (atype.endsWith("[]")) atype.dropLast(2) else atype
        return when {
            atype.endsWith("[]") && base in CONVERTER_TYPES ->
                "for (const auto& e : ret) IpcConverters::ToProto(e, reply.add_value());"
            atype.endsWith("[]") && base == "byte" -> "reply.set_value(ret.data(), ret.size());"
            atype.endsWith("[]") -> "for (const auto& e : ret) reply.add_value(e);"
            atype.endsWith("[N]") ->
                "for (const auto& e : ret) IpcConverters::ToProto(e, reply.add_value());"
            atype in CONVERTER_TYPES -> "IpcConverters::ToProto(ret, reply.mutable_value());"
            atype in ENUMS -> "reply.set_value(static_cast<suyu::ipc::$atype>(ret));"
            else -> "reply.set_value(ret);"
        }
    }

    /** expr converting reply.value() to native; null if void. */
    private fun cppRetFromProto(atype: String): String? {
        if (atype == "void") return null
        val base = if (atype.endsWith("[]")) atype.dropLast(2) else atype
        return when {
            atype.endsWith("[]") && base in CONVERTER_TYPES ->
                "for (const auto& e : reply.value()) " +
                    "IpcConverters::FromProto(e, &ret->emplace_back());"
            atype.endsWith("[]") && base == "String" ->
                "ret->assign(reply.value().begin(), reply.value().end());"
            atype.endsWith("[]") && base == "byte" ->
                "ret->assign(reinterpret_cast<const uint8_t*>(reply.value().data()), " +
                    "reply.value().size());"
            atype.endsWith("[]") -> "for (const auto e : reply.value()) ret->push_back(e);"
            atype.endsWith("[N]") ->
                "for (size_t i = 0; i < static_cast<size_t>(reply.value_size()) && " +
                    "i < ret->size(); ++i) " +
                    "IpcConverters::FromProto(reply.value(static_cast<int>(i)), &(*ret)[i]);"
            atype in CONVERTER_TYPES -> "IpcConverters::FromProto(reply.value(), ret);"
            atype in ENUMS -> "*ret = static_cast<int32_t>(reply.value());"
            else -> "*ret = reply.value();"
        }
    }

    private fun emitBackendDispatch(methods: List<Method>): Pair<String, String> {
        val h = mutableListOf<String>()
        h.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        h.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        h.add(GEN_NOTE_CPP)
        h.add("")
        h.add("#pragma once")
        h.add("")
        h.add("#include <cstdint>")
        h.add("#include <string>")
        h.add("")
        h.add("// Dispatch one decoded backend call. method is the positive method id from")
        h.add("// suyu_ipc.proto; payload holds the serialized *Request message. Returns")
        h.add("// false if the method id is unknown.")
        h.add(
            "bool DispatchBackendCall(int32_t method, const std::string& payload, " +
                "std::string* reply_payload);"
        )

        val c = mutableListOf<String>()
        c.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        c.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        c.add(GEN_NOTE_CPP)
        c.add("")
        c.add("#include \"backend_dispatch.h\"")
        c.add("")
        c.add("#include \"binder.h\"")
        c.add("#include \"ipc_converters.h\"")
        c.add("#include \"suyu_ipc.pb.h\"")
        c.add("")
        c.add(
            "bool DispatchBackendCall(int32_t method, const std::string& payload, " +
                "std::string* reply_payload) {"
        )
        c.add("    using namespace suyu::ipc;")
        c.add("    auto& binder = Binder::Instance();")
        c.add("    switch (method) {")
        for (m in methods) {
            val name = m.name
            c.add("    case $name: {")
            c.add("        ${name}Request req;")
            c.add("        req.ParseFromString(payload);")
            val callArgs = m.args.map { (atype, aname) ->
                val ct = cppType(atype)
                val acc = cppAcc(aname)
                when {
                    ct == "std::string" -> "req.$acc()"
                    ct.startsWith("std::vector<") -> {
                        val inner = ct.removePrefix("std::vector<").dropLast(1)
                        if (isStructNative(inner)) {
                            "[&] { std::vector<$inner> v; v.reserve(req.${acc}_size()); " +
                                "for (const auto& e : req.$acc()) { v.emplace_back(); " +
                                "IpcConverters::FromProto(e, &v.back()); } return v; }()"
                        } else {
                            "std::vector<$inner>(req.$acc().begin(), req.$acc().end())"
                        }
                    }
                    ct.startsWith("std::array<") -> {
                        val inner = ct.removePrefix("std::array<").substringBeforeLast(',')
                        "[&] { $ct arr{}; const auto& src = req.$acc(); " +
                            "for (size_t i = 0; i < static_cast<size_t>(src.size()) && " +
                            "i < arr.size(); ++i) " +
                            "IpcConverters::FromProto(src[static_cast<int>(i)], &arr[i]); " +
                            "return arr; }()"
                    }
                    isStructNative(ct) ->
                        "[&] { $ct tmp{}; IpcConverters::FromProto(req.$acc(), &tmp); " +
                            "return tmp; }()"
                    atype in ENUMS -> "static_cast<$ct>(req.$acc())"
                    else -> "req.$acc()"
                }
            }
            if (m.ret == "void") {
                c.add("        binder.$name(${callArgs.joinToString(", ")});")
                c.add("        ${name}Reply().SerializeToString(reply_payload);")
            } else {
                val retCt = cppType(m.ret)
                if (retCt.startsWith("std::vector") || retCt.startsWith("std::array") ||
                    isStructNative(retCt) || retCt == "std::string"
                ) {
                    c.add("        $retCt ret;")
                } else {
                    c.add("        $retCt ret{};")
                }
                val joined = callArgs.joinToString(", ")
                c.add("        binder.$name(${if (joined.isEmpty()) "" else "$joined, "}&ret);")
                c.add("        ${name}Reply reply;")
                cppRetToProto(m.ret)?.let { c.add("        $it") }
                c.add("        reply.SerializeToString(reply_payload);")
            }
            c.add("        return true;")
            c.add("    }")
        }
        c.add("    default:")
        c.add("        return false;")
        c.add("    }")
        c.add("}")
        return h.joinToString("\n") to c.joinToString("\n")
    }

    private fun emitFrontendClient(methods: List<Method>): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_CPP)
        out.add("")
        out.add("#pragma once")
        out.add("")
        out.add("#include <cstdint>")
        out.add("#include <string>")
        out.add("#include <vector>")
        out.add("")
        out.add("#include \"ipc_transport.h\"")
        out.add("#include \"ipc_converters.h\"")
        out.add("#include \"native_types.h\"")
        out.add("#include \"suyu_ipc.pb.h\"")
        out.add("")
        out.add("// Client for calls from the backend process into the Android app process.")
        out.add("// Each method blocks until the app replies; nested backend calls arriving")
        out.add("// while waiting are dispatched locally by TransactFrontend().")
        out.add("struct FrontendClient")
        out.add("{")
        out.add("    static FrontendClient& Instance() {")
        out.add("        static FrontendClient instance;")
        out.add("        return instance;")
        out.add("    }")
        out.add("")
        for (m in methods) {
            val name = m.name
            val params = m.args.map { (atype, aname) ->
                var ct = cppType(atype)
                ct = when {
                    ct == "std::string" -> "const std::string&"
                    ct.startsWith("std::vector") || ct.startsWith("std::array") || isStructNative(
                        ct
                    ) -> "const $ct&"
                    else -> ct
                }
                "$ct $aname"
            }
            val retParam = if (m.ret == "void") "" else "${cppType(m.ret)}* ret"
            val all = (params + listOfNotNull(retParam.ifEmpty { null })).joinToString(", ")
            out.add("    void $name($all) {")
            out.add("        suyu::ipc::${name}Request req;")
            for ((atype, aname) in m.args) {
                out.add("        ${cppArgToProto(atype, aname)}")
            }
            out.add("        std::string payload;")
            out.add("        req.SerializeToString(&payload);")
            out.add("        std::string rep;")
            out.add(
                "        TransactFrontend(" +
                    "static_cast<int32_t>(suyu::ipc::FrontendMethod::$name), " +
                    "payload, &rep);"
            )
            if (m.ret != "void") {
                out.add("        suyu::ipc::${name}Reply reply;")
                out.add("        reply.ParseFromString(rep);")
                cppRetFromProto(m.ret)?.let { out.add("        $it") }
            }
            out.add("    }")
            out.add("")
        }
        out.add("};")
        return out.joinToString("\n")
    }

    // ------------------------------------------------------------------
    // Kotlin emitters
    // ------------------------------------------------------------------

    private fun ktArgToProto(atype: String, aname: String, vname: String): String {
        val cn = upperCamel(aname)
        val base = if (isArray(atype)) baseOf(atype) else atype
        return when {
            atype == "byte[]" -> ".set$cn(ByteString.copyFrom($vname))"
            atype == "byte" -> ".set$cn($vname.toInt())"
            isArray(atype) && base in STRUCT_MAP -> ".addAll$cn($vname.asList())"
            isArray(atype) -> ".addAll$cn($vname.toList())"
            else -> ".set$cn($vname)"
        }
    }

    private fun ktRetFromProto(atype: String): String {
        val base = if (atype.endsWith("[]")) atype.dropLast(2) else atype
        return when {
            atype == "void" -> throw IllegalArgumentException("void has no reply expression")
            atype.endsWith("[]") && base in STRUCT_MAP -> "reply.valueList.toTypedArray()"
            atype.endsWith("[]") && base == "byte" -> "reply.value.toByteArray()"
            atype.endsWith("[]") && base == "int" -> "reply.valueList.toIntArray()"
            atype.endsWith("[]") && base == "boolean" -> "reply.valueList.toBooleanArray()"
            atype.endsWith("[]") && base == "double" -> "reply.valueList.toDoubleArray()"
            atype.endsWith("[]") -> "reply.valueList.toTypedArray()"
            atype.endsWith("[N]") -> "reply.valueList.toTypedArray()"
            atype in STRUCT_MAP -> "reply.value"
            atype == "byte[]" -> "reply.value.toByteArray()"
            atype == "byte" -> "reply.value.toByte()"
            else -> "reply.value"
        }
    }

    private fun emitBackendApiKt(methods: List<Method>): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_KT)
        out.add("// Typed client for the emulator-core backend process; serializes protobuf")
        out.add("// requests onto the socketpair channel to the backend.")
        out.add("")
        out.add("package org.yuzu.yuzu_emu")
        out.add("")
        out.add("import com.google.protobuf.ByteString")
        out.add("import org.yuzu.yuzu_emu.ipc.*")
        out.add("")
        out.add("class BackendApi(private val channel: (Int, ByteArray) -> ByteArray) {")
        out.add("")
        out.add("    companion object {")
        for ((i, m) in methods.withIndex()) {
            out.add("        private const val M_${m.name} = ${i + 1}")
        }
        out.add("    }")
        out.add("")
        for (m in methods) {
            val name = m.name
            val params = m.args.joinToString(", ") { (atype, aname) -> "$aname: ${ktType(atype)}" }
            val sigRet = if (ktType(m.ret) == "Unit") "" else ": ${ktType(m.ret)}"
            out.add("    fun $name($params)$sigRet {")
            if (m.args.isNotEmpty()) {
                val builderArgs = m.args.joinToString("") { (atype, aname) ->
                    "\n            ${ktArgToProto(
                        atype,
                        aname,
                        aname
                    )}"
                }
                out.add("        val request = ${name}Request.newBuilder()$builderArgs")
                out.add("            .build()")
            } else {
                out.add("        val request = ${name}Request.getDefaultInstance()")
            }
            out.add("        val replyBytes = channel(M_$name, request.toByteArray())")
            if (m.ret != "void") {
                out.add("        val reply = ${name}Reply.parseFrom(replyBytes)")
                out.add("        return ${ktRetFromProto(m.ret)}")
            }
            out.add("    }")
            out.add("")
        }
        out.add("}")
        return out.joinToString("\n")
    }

    private fun emitFrontendDispatcherKt(methods: List<Method>): String {
        val out = mutableListOf<String>()
        out.add("// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project")
        out.add("// SPDX-License-Identifier: GPL-3.0-or-later")
        out.add(GEN_NOTE_KT)
        out.add("// Dispatches backend -> app calls by method id.")
        out.add("")
        out.add("package org.yuzu.yuzu_emu")
        out.add("")
        out.add("import com.google.protobuf.ByteString")
        out.add("import org.yuzu.yuzu_emu.ipc.*")
        out.add("")
        out.add("class FrontendDispatcher(private val frontend: Frontend) {")
        out.add("")
        out.add("    companion object {")
        for ((i, m) in methods.withIndex()) {
            out.add("        private const val M_${m.name} = ${i + 1}")
        }
        out.add("    }")
        out.add("")
        out.add("    fun dispatch(method: Int, payload: ByteArray): ByteArray {")
        out.add("        when (method) {")
        for (m in methods) {
            val name = m.name
            out.add("            M_$name -> {")
            out.add("                val request = ${name}Request.parseFrom(payload)")
            val callArgs = m.args.map { (atype, aname) ->
                when {
                    atype == "byte[]" -> "request.$aname.toByteArray()"
                    atype.endsWith("[]") || atype.endsWith("[N]") ->
                        "request.${aname}List.toTypedArray()"
                    else -> "request.$aname"
                }
            }
            val call = "frontend.$name(${callArgs.joinToString(", ")})"
            if (m.ret == "void") {
                out.add("                $call")
                out.add("                return ${name}Reply.getDefaultInstance().toByteArray()")
            } else {
                out.add("                val result = $call")
                val rt = m.ret
                val base = if (rt.endsWith("[]")) {
                    rt.dropLast(2)
                } else {
                    rt.dropLast(
                        if (rt.endsWith("[N]")) 3 else 0
                    )
                }
                when {
                    (rt.endsWith("[]") || rt.endsWith("[N]")) && base == "byte" -> {
                        out.add("                val reply = ${name}Reply.newBuilder()")
                        out.add("                    .setValue(ByteString.copyFrom(result))")
                        out.add("                    .build()")
                    }
                    (rt.endsWith("[]") || rt.endsWith("[N]")) && base in STRUCT_MAP -> {
                        out.add("                val reply = ${name}Reply.newBuilder()")
                        out.add("                    .addAllValue(result.asList())")
                        out.add("                    .build()")
                    }
                    rt.endsWith("[]") || rt.endsWith("[N]") -> {
                        out.add("                val reply = ${name}Reply.newBuilder()")
                        out.add("                    .addAllValue(result.toList())")
                        out.add("                    .build()")
                    }
                    else -> {
                        out.add(
                            "                val reply = ${name}Reply.newBuilder()" +
                                ".setValue(result).build()"
                        )
                    }
                }
                out.add("                return reply.toByteArray()")
            }
            out.add("            }")
        }
        out.add(
            "            else -> throw " +
                "IllegalArgumentException(\"Unknown frontend method: \$method\")"
        )
        out.add("        }")
        out.add("    }")
        out.add("}")
        return out.joinToString("\n")
    }

    // ------------------------------------------------------------------
    // entry point
    // ------------------------------------------------------------------

    fun generate(descriptorSets: List<File>, cppOut: File?, ktOut: File?) {
        require(cppOut != null || ktOut != null) { "at least one output directory is required" }

        val model = parseProto(descriptorSets)
        val backendMethods = buildMethods(model.backendMethods, model.messages)
        val frontendMethods = buildMethods(model.frontendMethods, model.messages)

        val parcelables = model.messages
            .filterKeys { it in CONVERTER_TYPES }
            .map { (name, fields) ->
                name to fields.map { (t, r, f) -> modelType(t, r, name, f) to f }
            }
            .toMap(LinkedHashMap())

        val outputs = LinkedHashMap<File, String>()
        if (cppOut != null) {
            cppOut.mkdirs()
            outputs[File(cppOut, "binder.h")] = emitBinderH(backendMethods)
            outputs[File(cppOut, "ipc_converters.h")] = emitConvertersH()
            outputs[File(cppOut, "ipc_converters.cpp")] = emitConvertersCpp(parcelables)
            outputs[File(cppOut, "frontend_client.h")] = emitFrontendClient(frontendMethods)
            val (dh, dc) = emitBackendDispatch(backendMethods)
            outputs[File(cppOut, "backend_dispatch.h")] = dh
            outputs[File(cppOut, "backend_dispatch.cpp")] = dc
        }
        if (ktOut != null) {
            ktOut.mkdirs()
            outputs[File(ktOut, "BackendApi.kt")] = emitBackendApiKt(backendMethods)
            outputs[File(ktOut, "FrontendDispatcher.kt")] = emitFrontendDispatcherKt(
                frontendMethods
            )
        }

        for ((path, content) in outputs) {
            path.writeText(content + "\n")
            println("wrote $path")
        }

        println(
            "backend methods: ${backendMethods.size}, frontend methods: ${frontendMethods.size}"
        )
    }
}

/**
 * Generates the suyu multiprocess IPC sources (Kotlin app client/dispatcher
 * and C++ backend binder/dispatch/converters) from the protoc-produced
 * descriptor set of suyu_ipc.proto.
 * Outputs are build artifacts; they must not be checked in.
 */
abstract class GenerateIpcApiTask : DefaultTask() {

    @get:InputFiles
    abstract val descriptorSets: ConfigurableFileCollection

    @get:OutputDirectory
    abstract val kotlinOut: DirectoryProperty

    @get:OutputDirectory
    abstract val cppOut: DirectoryProperty

    @TaskAction
    fun run() {
        ProtoGen.generate(
            descriptorSets.files.filter { it.isFile },
            cppOut.get().asFile,
            kotlinOut.get().asFile
        )
    }
}
