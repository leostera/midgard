defmodule HelloWorker.Midgard do
  use Midgard.Project

  def project do
    [workers: [hello_worker: [entry: HelloWorker]]]
  end
end
