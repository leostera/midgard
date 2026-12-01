defmodule TodoWorker.Midgard do
  use Midgard.Project

  def project do
    [workers: [todo_worker: [entry: TodoWorker]]]
  end
end
