// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
// One send-only WebRTC endpoint per authorized viewer. No HTTP server, no
// devices, no STUN/TURN services. The parent owns authorization and media.
package main

import (
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"strings"
	"sync"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/interceptor"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
	"github.com/pion/rtp/codecs"
	"github.com/pion/webrtc/v4"
)

var out = json.NewEncoder(os.Stdout)
var lock sync.Mutex

func notify(kind, value string) {
	lock.Lock()
	defer lock.Unlock()
	if err := out.Encode(map[string]string{"event": kind, "data": value}); err != nil {
		os.Exit(1)
	}
}

func main() {
	if len(os.Args) != 3 {
		return
	}
	local, peer := net.ParseIP(os.Args[1]), net.ParseIP(os.Args[2])
	if local.To4() == nil || peer.To4() == nil {
		return
	}
	if err := run(local, peer); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(local, peer net.IP) error {
	var se webrtc.SettingEngine
	se.SetNetworkTypes([]webrtc.NetworkType{webrtc.NetworkTypeUDP4})
	se.SetLite(true)
	se.SetIncludeLoopbackCandidate(local.IsLoopback())
	se.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	se.SetIPFilter(func(ip net.IP) bool { return ip.Equal(local) })
	se.SetRemoteIPFilter(func(ip net.IP) bool { return ip.Equal(peer) })
	var engine webrtc.MediaEngine
	h264 := webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeH264, ClockRate: 90000,
		SDPFmtpLine:  "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f",
		RTCPFeedback: []webrtc.RTCPFeedback{{Type: "nack"}, {Type: "nack", Parameter: "pli"}, {Type: "ccm", Parameter: "fir"}}}
	opus := webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeOpus, ClockRate: 48000, Channels: 2, SDPFmtpLine: "minptime=10;stereo=1;sprop-stereo=1;useinbandfec=1"}
	if err := engine.RegisterCodec(webrtc.RTPCodecParameters{RTPCodecCapability: h264, PayloadType: 102}, webrtc.RTPCodecTypeVideo); err != nil {
		return err
	}
	if err := engine.RegisterCodec(webrtc.RTPCodecParameters{RTPCodecCapability: opus, PayloadType: 111}, webrtc.RTPCodecTypeAudio); err != nil {
		return err
	}
	registry := &interceptor.Registry{}
	if err := webrtc.RegisterDefaultInterceptors(&engine, registry); err != nil {
		return err
	}
	api := webrtc.NewAPI(webrtc.WithSettingEngine(se), webrtc.WithMediaEngine(&engine), webrtc.WithInterceptorRegistry(registry))
	pc, err := api.NewPeerConnection(webrtc.Configuration{})
	if err != nil {
		return err
	}
	defer pc.Close()
	add := func(codec webrtc.RTPCodecCapability, id string) (*webrtc.TrackLocalStaticRTP, error) {
		t, e := webrtc.NewTrackLocalStaticRTP(codec, id, "desktop")
		if e != nil {
			return nil, e
		}
		trans, e := pc.AddTransceiverFromTrack(t, webrtc.RTPTransceiverInit{Direction: webrtc.RTPTransceiverDirectionSendonly})
		if e != nil {
			return nil, e
		}
		go func() {
			for {
				packets, _, e := trans.Sender().ReadRTCP()
				if e != nil {
					return
				}
				for _, p := range packets {
					switch p.(type) {
					case *rtcp.PictureLossIndication, *rtcp.FullIntraRequest:
						notify("key", "")
					}
				}
			}
		}()
		return t, nil
	}
	video, err := add(h264, "screen")
	if err != nil {
		return err
	}
	audio, err := add(opus, "system")
	if err != nil {
		return err
	}
	pc.OnConnectionStateChange(func(s webrtc.PeerConnectionState) {
		switch s {
		case webrtc.PeerConnectionStateConnected:
			notify("ready", "")
		case webrtc.PeerConnectionStateFailed, webrtc.PeerConnectionStateDisconnected:
			notify("failed", "")
		}
	})
	done := webrtc.GatheringCompletePromise(pc)
	offer, err := pc.CreateOffer(nil)
	if err != nil {
		return err
	}
	if err = pc.SetLocalDescription(offer); err != nil {
		return err
	}
	select {
	case <-done:
	case <-time.After(4 * time.Second):
		return fmt.Errorf("ICE timeout")
	}
	notify("offer", pc.LocalDescription().SDP)
	answered := false
	vseq, aseq := rtp.NewRandomSequencer(), rtp.NewRandomSequencer()
	pay := codecs.H264Payloader{}
	for {
		var header [9]byte
		if _, err = io.ReadFull(os.Stdin, header[:]); err != nil {
			return nil
		}
		n := binary.BigEndian.Uint32(header[1:5])
		stamp := binary.BigEndian.Uint32(header[5:])
		if n == 0 || n > 8*1024*1024 {
			return fmt.Errorf("invalid size")
		}
		payload := make([]byte, n)
		if _, err = io.ReadFull(os.Stdin, payload); err != nil {
			return err
		}
		switch header[0] {
		case 'D':
			if answered || n > 16384 {
				return fmt.Errorf("bad answer")
			}
			answered = true
			// ICE-lite learns the peer from authenticated checks on the selected
			// interface. Do not contact addresses supplied in a browser's SDP.
			lines := []string{}
			for _, line := range strings.Split(string(payload), "\n") {
				line = strings.TrimSpace(line)
				if line != "" && !strings.HasPrefix(line, "a=candidate:") && !strings.HasPrefix(line, "a=end-of-candidates") {
					lines = append(lines, line)
				}
			}
			err = pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: strings.Join(lines, "\r\n") + "\r\n"})
			if err != nil {
				return err
			}
		case 'V':
			parts := pay.Payload(1150, payload)
			for i, p := range parts {
				packet := &rtp.Packet{Header: rtp.Header{Version: 2, Marker: i == len(parts)-1, SequenceNumber: vseq.NextSequenceNumber(), Timestamp: stamp}, Payload: p}
				if err = video.WriteRTP(packet); err != nil {
					return err
				}
			}
		case 'A':
			packet := &rtp.Packet{Header: rtp.Header{Version: 2, SequenceNumber: aseq.NextSequenceNumber(), Timestamp: stamp}, Payload: payload}
			if err = audio.WriteRTP(packet); err != nil {
				return err
			}
		default:
			return fmt.Errorf("invalid command")
		}
	}
}
