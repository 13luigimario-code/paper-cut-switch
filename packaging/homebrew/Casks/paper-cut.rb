cask "paper-cut" do
  version "0.5.0"
  sha256 "ae1bab39d6a47fdf7f9a10a16df60641216c1b11ec8e15a379607ec3ff64907c"

  url "https://github.com/LLCOOLT/paper-cut/releases/download/v#{version}/papercut-#{version}-macos-arm64.zip"
  name "Paper Cut"
  desc "Native port of Paper Mario: The Thousand-Year Door, played from your own disc"
  homepage "https://github.com/LLCOOLT/paper-cut"

  livecheck do
    url :url
    strategy :github_latest
  end

  auto_updates true
  depends_on arch: :arm64
  depends_on macos: ">= :monterey"

  app "papercut-#{version}-macos-arm64/Paper Cut.app"

  caveats <<~EOS
    Paper Cut needs your own disc image of the GameCube game: nothing from the game comes with it.
    The first start of a release that isn't notarized needs Open Anyway, once,
    in System Settings > Privacy & Security.
  EOS
end
