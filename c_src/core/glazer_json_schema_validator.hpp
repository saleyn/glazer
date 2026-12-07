// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// JSON Schema validation engine — recursive validator with fail-fast and
// collect-all modes.
//
// Processes pre-compiled bytecode schema against Erlang terms.
// Handles error path tracking and constraint checking.
//-----------------------------------------------------------------------------
#pragma once

#include <bit>
#include <cassert>
#include <cstring>


#include "glazer_common.hpp"
#include "glazer_json_schema.hpp"

namespace glz {

using StrToIntPairVec = std::vector<std::pair<std::string_view, size_t>>;
using StrToVecStrVec  = std::vector<std::pair<std::string, std::vector<std::string>>>;
using StrVec          = std::vector<std::string_view>;
using IntVec          = std::vector<size_t>;

template <class B>
struct SchemaValidatorT {
  using Term  = typename B::Term;
  using Env   = typename B::Env;
  using Bytes = typename B::Bytes;

  SchemaValidatorT(Env* env, const CompiledSchemaT<B>& schema)
    : m_env(env), m_schema(schema)
  {}

  // Validate a term against schema with given options
  // Returns: {success, result_term}
  std::pair<bool, Term> validate(
    Term   term,
    ValidationMode mode,
    size_t         max_depth,
    size_t         max_errors,
    int            timeout_ms
  );

private:
  Env* m_env;
  const CompiledSchemaT<B>& m_schema;
  // Binary key terms for property names taken from the bytecode, reused across
  // the objects of one validation (names are looked up again per element)
  KeyCache<B> m_names;
  // The binary term for a property name, from the cache when possible
  Term name_term(std::string_view name);

  // Recursively validate a value against schema bytecode
  bool validate_value(
    Term       term,
    size_t             bytecode_offset,
    ValidationContextT<B>& ctx
  );

  // Validate type constraint
  bool check_type(Term term, uint8_t type_mask, ValidationContextT<B>& ctx);

  // Numeric constraints
  bool compare_to_bound(Term term, const Number& bound, int& cmp);
  bool check_minimum(Term term, const Number& min_val, ValidationContextT<B>& ctx);
  bool check_maximum(Term term, const Number& max_val, ValidationContextT<B>& ctx);
  bool check_exclusive_minimum(Term term, const Number& min_val, ValidationContextT<B>& ctx);
  bool check_exclusive_maximum(Term term, const Number& max_val, ValidationContextT<B>& ctx);
  bool integer_multiple(Term term, const Number& factor, bool& multiple);
  bool check_multiple_of(Term term, const Number& factor, ValidationContextT<B>& ctx);

  // Numeric bound as an Erlang term: integral bounds stay integers

  // String constraints
  bool check_min_length(Term term, size_t min_len, ValidationContextT<B>& ctx);
  bool check_max_length(Term term, size_t max_len, ValidationContextT<B>& ctx);
  bool check_pattern(Term term, size_t pattern_idx, ValidationContextT<B>& ctx);
  bool check_custom_format(Term term, size_t pattern_idx, ValidationContextT<B>& ctx);

  // Array constraints
  bool check_min_items(Term term, size_t min_items, ValidationContextT<B>& ctx);
  bool check_max_items(Term term, size_t max_items, ValidationContextT<B>& ctx);
  bool check_unique_items(Term term, ValidationContextT<B>& ctx);
  bool check_items(Term term, size_t items_schema_offset, size_t start, ValidationContextT<B>& ctx);
  bool check_prefix_items(Term term, const std::vector<size_t>& offsets, ValidationContextT<B>& ctx);

  // Object constraints
  bool check_min_properties(Term term, size_t min_props, ValidationContextT<B>& ctx);
  bool check_max_properties(Term term, size_t max_props, ValidationContextT<B>& ctx);
  bool check_required(Term term, const StrVec& required_fields, ValidationContextT<B>& ctx);
  bool get_map_field(Term map, std::string_view name, Term* out);

  bool check_properties(
    Term           term,
    const StrToIntPairVec& props,  // name -> program offset
    ValidationContextT<B>&     ctx
  );

  // Same result as check_properties, but walks the object's entries once and
  // matches each against the sorted names. Used when the object is not much
  // larger than the property list (see check_properties).
  bool check_properties_scan(
    Term term,
    const StrToIntPairVec& props,
    ValidationContextT<B>& ctx
  );
  bool check_additional_properties(
    Term       term,
    int                mode,          // 0: extra keys forbidden, 1: schema, 2: allowed (but evaluated)
    const StrVec&      declared,
    const IntVec&      patterns,      // keys matching these are not additional
    size_t             schema_offset, // used when has_schema
    ValidationContextT<B>& ctx
  );

  bool check_pattern_properties(
    Term term,
    const std::vector<std::pair<size_t, size_t>>& entries,  // pattern index -> program offset
    ValidationContextT<B>& ctx
  );
  bool check_property_names(Term term, size_t schema_offset, ValidationContextT<B>& ctx);
  bool check_contains(Term term, size_t schema_offset, size_t min_count, size_t max_count,
                      bool has_max, ValidationContextT<B>& ctx);
  bool check_const(Term term, size_t offset, size_t length, ValidationContextT<B>& ctx);
  bool check_enum(Term term, const std::vector<std::pair<size_t, size_t>>& values,
                  ValidationContextT<B>& ctx);

  // Compare an Erlang term with a value serialized by the compiler
  bool equal_encoded(Term term, const uint8_t* buf, size_t len, size_t& pos);
  // JSON equality between two Erlang terms (numbers compare by value)
  bool terms_equal(Term a, Term b);
  // Read a varint from a buffer; false on truncation
  static bool read_varint_at(const uint8_t* buf, size_t len, size_t& pos, uint64_t& out);

  // Logical operators
  bool check_not(Term term, size_t not_schema_offset, ValidationContextT<B>& ctx);
  bool check_any_of(Term term, const std::vector<size_t>& schemas, ValidationContextT<B>& ctx);
  bool check_one_of(Term term, const std::vector<size_t>& schemas, ValidationContextT<B>& ctx);
  bool check_all_of(Term term, const std::vector<size_t>& schemas, ValidationContextT<B>& ctx);
  bool check_if_then_else(Term term, size_t if_off, size_t then_off, size_t else_off, ValidationContextT<B>& ctx);

  // Dependencies
  bool check_dependent_required(
    Term          term,
    const StrToVecStrVec& deps,
    ValidationContextT<B>&    ctx
  );
  bool check_dependent_schemas(
    Term           term,
    const StrToIntPairVec& deps,
    ValidationContextT<B>&     ctx
  );

  // Does term satisfy the program at offset? Errors are discarded. When it does,
  // its annotations are merged into `annotations` (may be null).
  bool matches(Term term, size_t offset, ValidationContextT<B>& ctx, Evaluated* annotations);

  // Validate a child instance: its keywords record into their own annotations
  bool validate_child(Term term, size_t offset, ValidationContextT<B>& ctx);

  // Validate an applicator ($ref, allOf, if/then/else, ...): it has its own
  // annotations, which are merged into the parent instance's annotations
  bool validate_applicator(Term term, size_t offset, ValidationContextT<B>& ctx);

  static void merge_evaluated(Evaluated& into, const Evaluated& from);

  bool check_unevaluated_properties(Term term, bool forbid, size_t schema_offset, ValidationContextT<B>& ctx);
  bool check_unevaluated_items(Term term, bool forbid, size_t schema_offset, ValidationContextT<B>& ctx);

  // Read a program index from bytecode and return its start offset
  bool read_program(size_t& bytecode_offset, size_t& out_offset);

  static constexpr size_t NO_BRANCH = static_cast<size_t>(-1);

  // Helper: get int64 value from term
  bool get_number_double(Term term, double& out);

  // Helper: get string from binary or atom
  bool get_string(Term term, std::string& out);

  // Helper: make error tuple
  Term make_error_tuple(const ValidationErrorT<B>& err);

  // Helper: error body {path, Path, {Reason, Detail}} shared by both forms
  Term make_error_body(const ValidationErrorT<B>& err);

  // Helper: make error list (works with std::vector or SmallVec)
  template<typename ErrorVec>
  Term make_error_list(const ErrorVec& errors);

  // Read varint from bytecode
  bool read_varint(size_t& offset, uint64_t& out);
  bool read_double(size_t& offset, double& out);
  bool read_string(size_t& offset, std::string& out);
  bool key_view(Term key, std::string& scratch, std::string_view& out);
  // A string as a view into the bytecode (valid while the schema is alive)
  bool read_string_view(size_t& offset, std::string_view& out);

  // Build an Erlang binary from a std::string
  Term binary_term(std::string_view s);
};


// Forward declaration for format validator (defined in .hxx)
template <class B>
bool check_format_value(typename B::Env* env, typename B::Term term, std::string_view format);

}  // namespace glz

// Include implementation at end of header
#include "glazer_json_schema_validator.hxx"