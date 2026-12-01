defmodule Midgard.ProjectTest do
  use ExUnit.Case, async: true

  setup do
    root = Path.join(System.tmp_dir!(), "midgard-project-#{System.unique_integer([:positive])}")
    File.mkdir_p!(root)
    on_exit(fn -> File.rm_rf!(root) end)
    %{root: root}
  end

  defp write(root, body) do
    module = "ProjectTest#{System.unique_integer([:positive])}.Midgard"

    File.write!(Path.join(root, "midgard.exs"), """
    defmodule #{module} do
      use Midgard.Project

      def project do
        #{body}
      end
    end
    """)
  end

  test "reads the pin and the worker, and passes them on as flags", %{root: root} do
    write(
      root,
      ~s([midgard: "0.7", workers: [hello: [entry: Hello.Worker, function: :call, protocol: "raw.bytes.v1"]]])
    )

    assert {:ok, project} = Midgard.Project.load(root, "0.6")
    assert %Midgard.Project{midgard: "0.7", app: :hello, entry: Hello.Worker} = project

    assert Midgard.Project.flags(project) ==
             ~w(--app hello --entry Hello.Worker --function call --protocol raw.bytes.v1)
  end

  test "names Erlang entry modules as Erlang does", %{root: root} do
    write(root, ~s([workers: [hello: [entry: :hello_worker]]]))
    assert {:ok, project} = Midgard.Project.load(root, "0.6")
    assert project.midgard == "0.6", "the archive's version, without a pin"
    assert Midgard.Project.flags(project) == ~w(--app hello --entry hello_worker)
  end

  test "runs the archive's version with the binary's defaults without midgard.exs", %{root: root} do
    assert {:ok, %Midgard.Project{midgard: "0.6", app: nil, entry: nil} = project} =
             Midgard.Project.load(root, "0.6")

    assert Midgard.Project.flags(project) == []
  end

  test "says what replaces midgard.config.exs", %{root: root} do
    File.write!(Path.join(root, "midgard.config.exs"), "[entry: Hello, target: :libbeam]")
    assert {:error, message} = Midgard.Project.load(root, "0.6")
    assert message =~ "midgard.config.exs is replaced by midgard.exs"
    assert message =~ "use Midgard.Project"
  end

  test "refuses what it can't pass on", %{root: root} do
    refused = fn body ->
      write(root, body)
      assert {:error, message} = Midgard.Project.load(root, "0.6")
      message
    end

    assert refused.(~s([midgard: "0.6.1"])) =~ ~s(must be a MAJOR.MINOR version such as "0.6")
    assert refused.(~s([midgard: "0.6", target: :libbeam])) =~ "doesn't take :target"

    assert refused.(~s([workers: [a: [entry: A], b: [entry: B]]])) =~
             "holds one worker for now, not 2"

    assert refused.(~s([workers: [a: [entry: A, limits: []]]])) =~
             "the a worker doesn't take :limits"

    assert refused.(~s([workers: [a: [protocol: "http"]]])) =~
             ~s(must be "midgard.bytes.v1" or "raw.bytes.v1")

    assert refused.(~s([workers: [a: [entry: "A"]]])) =~ "the a worker's entry: must be a module"
    assert refused.(~s(:nope)) =~ "project/0 must return a keyword list"

    File.write!(Path.join(root, "midgard.exs"), "defmodule NotAProject do\nend\n")
    assert {:error, message} = Midgard.Project.load(root, "0.6")
    assert message =~ "must define a module that does `use Midgard.Project`"

    File.write!(Path.join(root, "midgard.exs"), "defmodule Broken do")
    assert {:error, message} = Midgard.Project.load(root, "0.6")
    assert message =~ "doesn't compile"
  end
end
