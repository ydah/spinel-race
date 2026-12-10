# Two threads fill a lazily built cache: ||= reads, then writes.
class Config
  def initialize
    @mode = nil
  end

  def mode
    @mode ||= "fast"
  end
end

cfg = Config.new
ts = 2.times.map { Thread.new { cfg.mode } }
ts.each(&:join)
puts cfg.mode
