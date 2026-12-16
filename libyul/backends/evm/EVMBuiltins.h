/*
	This file is part of solidity.

	solidity is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	solidity is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with solidity.  If not, see <http://www.gnu.org/licenses/>.
*/
// SPDX-License-Identifier: GPL-3.0

#pragma once

#include <libyul/backends/evm/AbstractAssembly.h>

#include <libyul/ControlFlowSideEffects.h>
#include <libyul/Dialect.h>
#include <libyul/SideEffects.h>

#include <array>
#include <bitset>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace solidity::yul
{

enum class LiteralKind;
class Object;

/// Context used during code generation.
struct BuiltinContext
{
	Object const* currentObject = nullptr;
	/// Mapping from named objects to abstract assembly sub IDs.
	std::map<std::string, AbstractAssembly::SubID> subIDs;
};

struct BuiltinFunction
{
	std::string name;
	size_t numParameters;
	size_t numReturns;
	SideEffects sideEffects;
	ControlFlowSideEffects controlFlowSideEffects;
	/// If true, this is the msize instruction or might contain it.
	bool isMSize = false;
	/// Must be empty or the same length as the arguments.
	/// If set at index i, the i'th argument has to be a literal which means it can't be moved to variables.
	std::vector<std::optional<LiteralKind>> literalArguments{};
	std::optional<LiteralKind> literalArgument(size_t i) const
	{
		return literalArguments.empty() ? std::nullopt : literalArguments.at(i);
	}
	std::optional<evmasm::Instruction> instruction;
	/// Function to generate code for the given function call and append it to the abstract
	/// assembly. Expects all non-literal arguments of the call to be on stack in reverse order
	/// (i.e. right-most argument pushed first).
	/// Expects the caller to set the source location.
	/// Not to be called directly, use AbstractAssembly::appendBuiltinCall instead.
	std::function<void(FunctionCall const&, AbstractAssembly&, BuiltinContext&)> generateCode;
};

/// Collection of all possible EVM builtin functions.
/// Each builtin can have one (or multiple) scopes, which define whether, e.g., it requires object access.
/// Using this class as single source of truth for builtin functions makes sure that these are consistent over
/// EVM dialects. If the order were to depend on the EVM dialect - which can easily happen using conditionals -,
/// different dialects' builtin handles become inherently incompatible.
/// Since a handle refers to the same builtin in every EVM dialect, it can be resolved without a dialect.
class EVMBuiltins
{
	static std::size_t constexpr instructionBit = 0;
	static std::size_t constexpr replacedInstructionBit = 1;
	static std::size_t constexpr objectAccessBit = 2;

public:
	struct Scopes
	{
		/// whether the corresponding evm builtin function is an instruction builtin
		bool instruction() const { return value.test(instructionBit); }
		/// whether the corresponding evm builtin has been replaced by another builtin, ie, should be skipped
		bool replaced() const { return value.test(replacedInstructionBit); }
		/// if true, the evm builtin function is only valid when object access is given
		bool requiresObjectAccess() const { return value.test(objectAccessBit); }

		Scopes operator|(Scopes const& _other) const
		{
			Scopes result = *this;
			result |= _other;
			return result;
		}

		Scopes& operator|=(Scopes const& _other)
		{
			value |= _other.value;
			return *this;
		}

		std::bitset<3> value;
	};

	static size_t constexpr verbatimMaxInputSlots = 100;
	static size_t constexpr verbatimMaxOutputSlots = 100;

	/// @returns all builtins except for the verbatim ones, together with their scopes.
	static std::vector<std::tuple<Scopes, BuiltinFunction>> const& functions();
	/// @returns the handle of the builtin at @a _index of functions().
	static BuiltinHandle handle(size_t _index) { return {verbatimIDOffset + _index}; }
	/// @returns the handle of the verbatim builtin with the given numbers of arguments and return variables.
	static BuiltinHandle verbatimHandle(size_t _arguments, size_t _returnVariables);
	/// @returns the builtin @a _handle refers to.
	static BuiltinFunction const& builtin(BuiltinHandle const& _handle);

	static SideEffects sideEffectsOfInstruction(evmasm::Instruction _instruction);

private:
	static Scopes constexpr instruction{1 << instructionBit};
	static Scopes constexpr replaced{1 << replacedInstructionBit};
	static Scopes constexpr objectAccess{1 << objectAccessBit};

	/// The handles of the verbatim builtins are below this offset, the handles of all other builtins above it.
	static size_t constexpr verbatimIDOffset = verbatimMaxInputSlots * verbatimMaxOutputSlots;

	EVMBuiltins();
	static EVMBuiltins const& instance();
	static BuiltinFunction createVerbatimFunction(size_t _arguments, size_t _returnVariables);

	std::vector<std::tuple<Scopes, BuiltinFunction>> m_scopesAndFunctions;
	/// Verbatim builtins, created on first use.
	std::array<std::unique_ptr<BuiltinFunction>, verbatimIDOffset> mutable m_verbatimFunctions{};
};

}
