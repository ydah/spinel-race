# Two threads fill a lazily built cache: ||= reads, then writes.
class Config
  def settings
    @settings ||= { "mode" => "fast" }
  end
end

cfg = Config.new
ts = 2.times.map { Thread.new { cfg.settings["mode"] } }
ts.each(&:join)
puts cfg.settings["mode"]
