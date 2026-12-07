defmodule Glazer do
  @moduledoc """
  Top-level helpers for integers beyond the JSON, YAML and CSV formats.

  Integers of any size are converted exactly between Erlang integers and their
  decimal string form. The Erlang functions are `:glazer.encode_integer/1`,
  `:glazer.decode_integer/1` and `:glazer.try_decode_integer/1`; the functions
  here wrap them with Elixir conventions.

  ## Example

  ```elixir
  iex> Glazer.encode_integer!(123456789012345678901234567890)
  "123456789012345678901234567890"

  iex> Glazer.decode_integer("123456789012345678901234567890")
  {:ok, 123456789012345678901234567890}

  iex> Glazer.decode_integer!("123456789012345678901234567890")
  123456789012345678901234567890

  iex> Glazer.decode_integer("not a number")
  {:error, :invalid_number_format}
  ```
  """

  @typedoc """
  Build information returned by `info/0`.

  - `app_version`: Release version from `src/glazer.app.src`
  - `version`: Full version including git commit hash
  - `pgo`: Whether Profile-Guided Optimization was used
  - `optimization`: Optimization level (O0, O1, O2, O3, or none)
  - `regex_engine`: Regex engine used for schema validation: `{:pcre2, :static}`,
    `{:pcre2, :dynamic}`, or `{:srell, :static}`
  - `jq_support`: Whether libjq is available for `Glazer.JSON.query!/2` (which calls `:glazer_json.query/2`)
  """
  @type info :: %{
    app_version:  binary,
    version:      binary,
    pgo:          boolean,
    optimization: binary,
    regex_engine: {:pcre2, :static | :dynamic} | {:srell, :static},
    jq_support:   boolean
  }

  @doc """
  Encode an integer to its decimal string form. Raises `ArgumentError` when
  `int` is not an integer.
  """
  @spec encode_integer!(integer) :: binary
  def encode_integer!(int) when is_integer(int), do: :glazer.encode_integer(int)

  def encode_integer!(other) do
    raise ArgumentError, "expected an integer, got: #{inspect(other)}"
  end

  @doc """
  Decode a decimal string to an integer, returning `{:ok, integer}`, or
  `{:error, :invalid_number_format}` for anything else.
  """
  @spec decode_integer(binary | iolist) :: {:ok, integer} | {:error, :invalid_number_format}
  defdelegate decode_integer(string), to: :glazer, as: :try_decode_integer

  @doc """
  Like `decode_integer/1`, but returns the integer directly and raises
  `Glazer.ParseError` on invalid input.
  """
  @spec decode_integer!(binary | iolist) :: integer
  def decode_integer!(string) do
    case :glazer.try_decode_integer(string) do
      {:ok,    int} -> int
      {:error, why} -> raise Glazer.ParseError, message: to_string(why)
    end
  end

  @doc """
  Return build and runtime information about the loaded Glazer NIF.

  Returns a map with:
  - `app_version`: Release version from `src/glazer.app.src`
  - `version`: Full version including git commit hash
  - `pgo`: Whether Profile-Guided Optimization was used
  - `optimization`: Optimization level (O0, O1, O2, O3, or none)
  - `regex_engine`: Schema validation engine and linking:
    - `{:pcre2, :static}`: PCRE2 statically linked
    - `{:pcre2, :dynamic}`: PCRE2 dynamically linked
    - `{:srell, :static}`: SRELL statically linked (always static)
  - `jq_support`: Whether libjq.so is loaded and available for queries

  ## Example

  ```elixir
  iex> Glazer.info()
  %{
    app_version: "1.3.0",
    version: "1.3.0-42-g1a2b3c",
    pgo: false,
    optimization: "O1",
    regex_engine: {:pcre2, :static},
    jq_support: false
  }
  ```
  """
  @spec info() :: info
  defdelegate info(), to: :glazer, as: :info
end
