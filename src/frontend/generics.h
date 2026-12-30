#pragma once

#include "frontend/ast.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace nife {

// Type substitution and inspection helpers used by the G1 template engine.
bool typeContainsTypeParam(const Type& type);
Type substituteTypeParams(const Type& type, const std::unordered_map<std::string, Type>& bindings);

// Structural, collision-free internal encoding and link names.
std::string encodeConcreteTypeMangle(const Type& type, const Program& program);
std::string encodeDelegateTypeMangle(const Type& type, const Program& program);
std::string genericDelegateTemplateName(const Type& type, const Program& program);
std::string encodeTypeArgsMangle(const std::vector<Type>& args, const Program& program);
std::string genericArgsKey(const std::vector<Type>& args, const Program& program);
std::string genericMethodArgsKey(const std::vector<Type>& ownerArgs,
                                 const std::vector<Type>& methodArgs, const Program& program);
std::string genericFunctionLinkName(const Function& tmpl, const std::vector<Type>& args,
                                    const Program& program);
std::string genericMethodLinkName(const StructDef& ownerTemplate, const std::vector<Type>& args,
                                  const std::string& methodName, const Program& program);
std::string genericMethodLinkName(const StructDef& ownerTemplate, const std::vector<Type>& ownerArgs,
                                  const std::string& methodName, const std::vector<Type>& methodArgs,
                                  const Program& program);
std::string genericEnumMethodLinkName(const EnumDef& ownerTemplate, const std::vector<Type>& args,
                                      const std::string& methodName, const Program& program);
std::string genericEnumMethodLinkName(const EnumDef& ownerTemplate, const std::vector<Type>& ownerArgs,
                                      const std::string& methodName, const std::vector<Type>& methodArgs,
                                      const Program& program);
std::string methodTypeArgsMangle(const std::vector<Type>& methodArgs, const Program& program);
std::string interfaceImplLinkName(const Type& self, const std::string& qualifiedInterface,
                                  const std::string& methodName, const Program& program);
std::string interfaceImplLinkName(const Type& self, const std::string& qualifiedInterface,
                                  const std::string& methodName,
                                  const std::vector<Type>& methodArgs, const Program& program);
std::string genericTemplateDisplayName(const std::string& name,
                                       const std::vector<TypeParam>& params);
std::string genericInstanceDisplayName(const std::string& name, const std::vector<Type>& args);
std::string genericMethodDisplayName(const std::string& ownerName,
                                     const std::vector<Type>& ownerArgs,
                                     const std::string& methodName,
                                     const std::vector<Type>& methodArgs);
std::unordered_map<std::string, Type> combineMethodTypeBindings(
    const std::vector<TypeParam>& ownerTypeParams, const std::vector<Type>& ownerArgs,
    const std::vector<TypeParam>& methodTypeParams, const std::vector<Type>& methodArgs);

// Deep clone helpers: substitute all type parameters and reset sema-derived fields.
std::unique_ptr<StructDef> cloneStructTemplateForInstance(
    const StructDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs);
std::unique_ptr<Function> cloneFunctionTemplateForInstance(
    const Function& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs, const std::string& linkName,
    int ownerId, const std::vector<TypeParam>* ownerTypeParams = nullptr);
std::unique_ptr<Function> cloneMethodTemplateForInstance(
    const Function& tmpl, const std::vector<TypeParam>& ownerTypeParams,
    const std::vector<Type>& ownerArgs, const std::vector<Type>& methodArgs,
    int ownerTemplateOrigin, const std::string& linkName, int ownerId);
std::unique_ptr<EnumDef> cloneEnumTemplateForInstance(
    const EnumDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs);
std::unique_ptr<DelegateDef> cloneDelegateTemplateForInstance(
    const DelegateDef& tmpl, const std::unordered_map<std::string, Type>& bindings,
    int templateOrigin, const std::vector<Type>& concreteArgs);

} // namespace nife
