class Nife < Formula
  desc "Compiler for the Nife programming language"
  homepage "https://github.com/DauphinDM/nife"
  url "https://github.com/DauphinDM/nife/releases/download/v0.5.0/nife-0.5.0.tar.gz"
  sha256 "2198f03af66a3baa4cfec5d72f1a336ce52c204ec260f604a0cc1b01b66afecc"
  license "LicenseRef-Nife"

  depends_on "cmake" => :build

  def install
    system "cmake", "-S", ".", "-B", "build",
           "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF", *std_cmake_args
    system "cmake", "--build", "build"
    system "cmake", "--install", "build"
  end

  test do
    assert_match "nifec 0.5.0", shell_output("#{bin}/nifec --version")
  end
end
