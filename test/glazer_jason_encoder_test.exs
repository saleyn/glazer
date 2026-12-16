defmodule Glazer.JSON.JasonEncoderTest do
  # Defines the global Jason.Encoder protocol, so tests must not run concurrently.
  use ExUnit.Case

  alias Glazer.JSON.JasonEncoder

  test "the fallback is installed when glazer loads, if Jason is not loaded" do
    refute Code.ensure_loaded?(Jason) and Code.ensure_loaded?(Jason.Encoder)
    assert JasonEncoder.installed?()
    assert Code.ensure_loaded?(Jason.Encoder)
    assert Code.ensure_loaded?(Jason.Encoder.Any)
  end

  test "install is idempotent" do
    assert JasonEncoder.install()
    assert JasonEncoder.installed?()
    assert Code.ensure_loaded?(Jason.Encoder)
  end

  test "the fallback Any impl raises for values without an implementation" do
    assert JasonEncoder.install()
    protocol = Module.concat([Jason, Encoder])
    assert_raise Protocol.UndefinedError, fn -> protocol.encode(%URI{}, []) end
  end
end
