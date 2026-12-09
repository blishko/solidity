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
/**
 * Full assembly stack that can support Yul as input.
 */

#pragma once

#include <liblangutil/CharStreamProvider.h>
#include <liblangutil/DebugInfoSelection.h>
#include <liblangutil/ErrorReporter.h>
#include <liblangutil/EVMVersion.h>
#include <liblangutil/Exceptions.h>

#include <libsolutil/JSON.h>

#include <libyul/Object.h>
#include <libyul/ObjectOptimizer.h>
#include <libyul/ObjectParser.h>

#include <libsolidity/interface/OptimiserSettings.h>

#include <libevmasm/LinkerObject.h>

#include <memory>
#include <optional>
#include <string>

namespace solidity::evmasm
{
class Assembly;
}

namespace solidity::langutil
{
class Scanner;
}

namespace solidity::yul
{
class AbstractAssembly;


struct MachineAssemblyObject
{
	std::shared_ptr<evmasm::LinkerObject> bytecode;
	std::shared_ptr<evmasm::Assembly> assembly;
	std::unique_ptr<std::string> sourceMappings;
	Json ethdebug = Json::object();
};

class YulFrontend;

/**
 * Optimizes, prints and compiles a parsed and analyzed Yul object.
 * Created by YulFrontend from successfully parsed and analyzed source.
 */
class YulStack: public langutil::CharStreamProvider
{
public:
	enum class Machine { EVM };

	/// @name Compatibility layer
	/// Parsing through the stack itself, to be replaced by YulFrontend in the callers.
	/// @{
	YulStack():
		YulStack(
			langutil::EVMVersion{},
			solidity::frontend::OptimiserSettings::none(),
			langutil::DebugInfoSelection::Default()
		)
	{}
	YulStack(
		langutil::EVMVersion _evmVersion,
		solidity::frontend::OptimiserSettings _optimiserSettings,
		langutil::DebugInfoSelection const& _debugInfoSelection,
		langutil::CharStreamProvider const* _soliditySourceProvider = nullptr,
		std::shared_ptr<ObjectOptimizer> _objectOptimizer = nullptr
	);

	/// @returns the char stream used during parsing
	langutil::CharStream const& charStream(std::string const& _sourceName) const override;

	/// Runs parsing and analysis steps, returns false if input cannot be assembled.
	/// Can only be called once. Errors, warnings and infos found are added to @a errors().
	bool parseAndAnalyze(std::string const& _sourceName, std::string const& _source);
	/// @}

	/// Run the optimizer suite. Can only be used with Yul or strict assembly.
	/// If the settings (see constructor) disabled the optimizer, nothing is done here.
	/// If the optimization fails, an error is reported and the object cannot be compiled anymore.
	void optimize(bool _viaSSACFG = false);

	/// Run the assembly step.
	MachineAssemblyObject assemble(Machine _machine, bool _viaSSACFG = false);

	/// Run the assembly step.
	/// In addition to the value returned by @a assemble, returns
	/// a second object that is the runtime code.
	/// Only available for EVM.
	std::pair<MachineAssemblyObject, MachineAssemblyObject>
	assembleWithDeployed(
		std::optional<std::string_view> _deployName = {},
		bool _viaSSACFG = false
	);

	/// Run the assembly step.
	/// Similar to @a assemblyWithDeployed, but returns EVM assembly objects.
	/// Only available for EVM.
	std::pair<std::shared_ptr<evmasm::Assembly>, std::shared_ptr<evmasm::Assembly>>
	assembleEVMWithDeployed(
		std::optional<std::string_view> _deployName = {},
		bool _viaSSACFG = false
	);

	/// @returns the errors generated during optimization and assembly.
	/// Their source locations refer to the source the object was parsed from.
	langutil::ErrorList const& errors() const { return m_errors; }
	bool hasErrors() const { return langutil::Error::containsErrors(m_errors); }
	bool hasErrorsWarningsOrInfos() const { return !m_errors.empty(); }

	/// Pretty-print the object.
	std::string print() const;
	Json astJson() const;

	/// Return the parsed and analyzed object.
	std::shared_ptr<Object> parserResult() const;

	Dialect const& dialect() const;

	langutil::DebugInfoSelection debugInfoSelection() const { return m_debugInfoSelection; }

private:
	friend class YulFrontend;

	YulStack(
		langutil::EVMVersion _evmVersion,
		solidity::frontend::OptimiserSettings _optimiserSettings,
		langutil::DebugInfoSelection const& _debugInfoSelection,
		langutil::CharStreamProvider const* _soliditySourceProvider,
		std::shared_ptr<ObjectOptimizer> _objectOptimizer,
		std::string _sourceName,
		std::shared_ptr<Object> _object
	);

	void compileEVM(yul::AbstractAssembly& _assembly, bool _optimize, bool _viaSSACFG) const;

	/// Prints the Yul object stored internally and parses it again.
	/// This ensures that the debug info in the AST matches the source that printing would produce
	/// rather than the initial source.
	/// @warning Does not update the error list to make it possible to report errors to the user
	/// even after the optimization has been performed.
	void reparse();

	langutil::EVMVersion m_evmVersion;
	solidity::frontend::OptimiserSettings m_optimiserSettings;
	langutil::DebugInfoSelection m_debugInfoSelection{};
	/// Provider of the Solidity sources that the Yul code was generated from.
	/// Necessary when code snippets are requested as a part of debug info. When null, code snippets are omitted.
	/// NOTE: Not owned by YulStack, the user must ensure that it is not destroyed before the stack is.
	langutil::CharStreamProvider const* m_soliditySourceProvider{};
	std::shared_ptr<ObjectOptimizer> m_objectOptimizer;

	/// Name of the source the object was parsed from.
	std::string m_sourceName;
	std::shared_ptr<yul::Object> m_parserResult;
	langutil::ErrorList m_errors;

	/// Compatibility layer: the frontend that parsed the object in @a parseAndAnalyze.
	std::shared_ptr<YulFrontend const> m_frontend;
};

/**
 * Parses and analyzes Yul source code.
 * Owns the source and the errors, warnings and infos found in it, and can provide the source to
 * format them, as well as errors reported later by the YulStack created from the source.
 */
class YulFrontend: public langutil::CharStreamProvider
{
public:
	YulFrontend():
		YulFrontend(
			langutil::EVMVersion{},
			solidity::frontend::OptimiserSettings::none(),
			langutil::DebugInfoSelection::Default()
		)
	{}
	/// The settings are passed to the YulStack created from the analyzed object.
	YulFrontend(
		langutil::EVMVersion _evmVersion,
		solidity::frontend::OptimiserSettings _optimiserSettings,
		langutil::DebugInfoSelection const& _debugInfoSelection,
		langutil::CharStreamProvider const* _soliditySourceProvider = nullptr,
		std::shared_ptr<ObjectOptimizer> _objectOptimizer = nullptr
	):
		m_evmVersion(_evmVersion),
		m_optimiserSettings(std::move(_optimiserSettings)),
		m_debugInfoSelection(_debugInfoSelection),
		m_soliditySourceProvider(_soliditySourceProvider),
		m_objectOptimizer(_objectOptimizer ? std::move(_objectOptimizer) : std::make_shared<ObjectOptimizer>())
	{}

	/// @returns the char stream used during parsing
	langutil::CharStream const& charStream(std::string const& _sourceName) const override;

	/// Parses the source. Can only be called once.
	/// @returns the parsed object or nullptr if the source could not be parsed.
	std::shared_ptr<Object> parse(std::string const& _sourceName, std::string const& _source);
	/// Analyzes an object returned by @a parse.
	/// @returns the stack holding the analyzed object or nullopt if the analysis failed.
	std::optional<YulStack> analyze(std::shared_ptr<Object> _object);
	/// Runs @a parse and @a analyze.
	std::optional<YulStack> parseAndAnalyze(std::string const& _sourceName, std::string const& _source);

	/// @returns the errors, warnings and infos found during parsing and analysis.
	langutil::ErrorList const& errors() const { return m_errors; }
	bool hasErrors() const { return langutil::Error::containsErrors(m_errors); }
	bool hasErrorsWarningsOrInfos() const { return !m_errors.empty(); }

private:
	bool analyze(Object& _object, langutil::ErrorReporter& _errorReporter);

	langutil::EVMVersion m_evmVersion;
	solidity::frontend::OptimiserSettings m_optimiserSettings;
	langutil::DebugInfoSelection m_debugInfoSelection{};
	langutil::CharStreamProvider const* m_soliditySourceProvider{};
	std::shared_ptr<ObjectOptimizer> m_objectOptimizer;

	std::unique_ptr<langutil::CharStream> m_charStream;
	langutil::ErrorList m_errors;
};

}
