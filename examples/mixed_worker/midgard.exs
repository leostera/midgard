defmodule MixedWorker.Midgard do
  use Midgard.Project

  def project do
    [workers: [mixed_worker: [entry: MixedWorker, protocol: "raw.bytes.v1"]]]
  end
end
