defmodule Glazer.JSON.JasonEncoder do
  @moduledoc false

  # Provides a `Jason.Encoder` protocol while the `:jason` application is not
  # loaded, so that `@derive {Jason.Encoder, ...}` keeps working without Jason.
  #
  # A build-time `defprotocol Jason.Encoder` would ship a `Jason.Encoder` beam
  # that duplicates the one in the `:jason` application, and `mix release`
  # refuses to build such a release. So the protocol is compiled from quoted code
  # by install/0 and kept only in memory. It is installed once when the glazer
  # application starts, and is not unloaded when the application stops.

  @installed_key {__MODULE__, :installed}

  # Compile-time switch, see Glazer.JSON.Encoder's documentation.
  @enabled Application.compile_env(:glazer, :jason_encoder_fallback, true)

  # Kept as source text rather than quoted AST: the `def` calls of defprotocol
  # must resolve to Protocol.def/1, and quoted code resolves them to Kernel.def.
  @impl_source ~S'''
    defprotocol Jason.Encoder do
      @moduledoc """
      Provides `Jason.Encoder` as a fallback while `Jason` is not loaded.
      Glazer installs it when its application starts, and removes it when
      the application stops. When `Jason` is loaded, its own protocol is used.
      """

      @fallback_to_any true
      def encode(value, opts)
    end

    defimpl Jason.Encoder, for: Any do
      alias Glazer.JSON.Encoder.DeriveHelper

      defmacro __deriving__(module, struct, opts) do
        fields = DeriveHelper.fields_to_encode(struct, opts)

        quote do
          defimpl Glazer.JSON.Encoder, for: unquote(module) do
            def encode(value, opts) do
              filtered = Map.take(value, unquote(fields))
              :glazer_json.encode(filtered, opts)
            end
          end

          defimpl Jason.Encoder, for: unquote(module) do
            def encode(value, _opts) do
              Glazer.JSON.Encoder.encode(value, [:use_nil])
            end
          end
        end
      end

      def encode(%_{} = struct, _opts) do
        raise Protocol.UndefinedError,
          protocol: @protocol,
          value: struct,
          description: """
          Jason.Encoder protocol is provided by Glazer as a fallback when \
          Jason is not available.

          If you own the struct, you can derive the implementation specifying \
          which fields should be encoded to JSON:

              @derive {Jason.Encoder, only: [....]}
              defstruct ...

          This will use Glazer's fast C++ NIF backend for JSON encoding.
          """
      end

      def encode(value, _opts) do
        raise Protocol.UndefinedError,
          protocol: @protocol,
          value: value,
          description: "Jason.Encoder protocol must always be explicitly implemented"
      end
    end
    '''

  @doc """
  Returns true if the `Jason.Encoder` fallback should be installed, according to
  the compile-time `:jason_encoder_fallback` setting. Defaults to true.
  """
  def enabled?, do: @enabled

  @doc "Returns true if the `Jason.Encoder` fallback is installed by Glazer."
  def installed? do
    :persistent_term.get(@installed_key, nil) != nil
  end

  @spec install() :: true
  @doc """
  Defines the `Jason.Encoder` fallback in memory. Does nothing if it is already
  installed, or if `Jason.Encoder` is already loaded (for example from `:jason`).
  Callers check `enabled?/0` first.
  """
  def install do
    cond do
      installed?() ->
        true

      Code.ensure_loaded?(Elixir.Jason.Encoder) ->
        true

      true ->
        modules =
          @impl_source
          |> Code.compile_string(__ENV__.file)
          |> Enum.map(fn {module, _binary} -> module end)

        :persistent_term.put(@installed_key, modules)
        true
    end
  end
end
