//  Copyright (c) 2015 - 2026, Intel Corporation
//  SPDX-License-Identifier: BSD-3-Clause
//

#![forbid(unsafe_code)]
#![deny(clippy::all)]
#![cfg_attr(
    not(test),
    deny(clippy::unwrap_used, clippy::expect_used, clippy::panic)
)]

use geopm_package::geopm_service_client::GeopmServiceClient;
use geopm_package::geopm_service_server::{GeopmService, GeopmServiceServer};
use geopm_package::{
    AccessLists, BatchKey, BatchRequest, BatchSession, ControlInfoList, Empty, GroupAccessRequest,
    InfoRequest, NameList, PidList, ProfileRequest, ReadRequest, Sample, SessionKey,
    SignalInfoList, TopoCache, WriteRequest,
};
use hyper_util::rt::TokioIo;
use std::error::Error;
use std::fs;
use std::future::Future;
use std::io;
use std::os::unix::fs::{FileTypeExt, MetadataExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::Duration;
use tokio::net::{UnixListener, UnixStream};
use tokio::signal::unix::{signal, Signal, SignalKind};
use tokio_stream::wrappers::UnixListenerStream;
use tonic::transport::server::UdsConnectInfo;
use tonic::transport::{Channel, Endpoint, Server, Uri};
use tonic::{Request, Response, Status};
use tower::service_fn;

pub mod geopm_package {
    tonic::include_proto!("geopm_package");
}

const RUN_DIR: &str = "/run/geopm";
const PRIVATE_SOCKET: &str = "grpc-private.sock";
const PUBLIC_SOCKET: &str = "grpc.sock";
// connect(2) needs write permission and GRPCServiceProxy also checks read.
const PUBLIC_SOCKET_MODE: u32 = 0o666;
const CONCURRENCY_LIMIT_PER_CONNECTION: usize = 16;
const REQUEST_TIMEOUT: Duration = Duration::from_secs(60);
const MAX_DECODING_MESSAGE_SIZE: usize = 4 * 1024 * 1024;

fn session_key_from_cred(uid: u32, pid: Option<i32>) -> Result<SessionKey, Status> {
    match pid {
        Some(pid) if pid > 0 => Ok(SessionKey {
            name: format!("{uid},{pid}"),
        }),
        _ => Err(Status::unauthenticated("peer process ID is unavailable")),
    }
}

fn session_key<T>(request: &Request<T>) -> Result<SessionKey, Status> {
    let cred = request
        .extensions()
        .get::<UdsConnectInfo>()
        .and_then(|info| info.peer_cred)
        .ok_or_else(|| Status::unauthenticated("peer credentials are unavailable"))?;
    session_key_from_cred(cred.uid(), cred.pid())
}

/// A request that geopmd authorizes by the session key it carries.
trait Authenticated {
    fn set_session_key(&mut self, key: SessionKey);
}

impl Authenticated for SessionKey {
    fn set_session_key(&mut self, key: SessionKey) {
        *self = key;
    }
}

macro_rules! impl_authenticated {
    ($($message:ty),* $(,)?) => {
        $(
            impl Authenticated for $message {
                fn set_session_key(&mut self, key: SessionKey) {
                    self.session_key = Some(key);
                }
            }
        )*
    };
}

impl_authenticated!(
    InfoRequest,
    BatchRequest,
    BatchSession,
    ReadRequest,
    WriteRequest,
    ProfileRequest,
    GroupAccessRequest,
);

/// Replace any session key sent by the client with one derived from the
/// credentials of its socket connection.
fn authenticate<T: Authenticated>(request: Request<T>) -> Result<T, Status> {
    let key = session_key(&request)?;
    let mut message = request.into_inner();
    message.set_session_key(key);
    Ok(message)
}

pub struct GeopmServiceImp {
    geopm_client: GeopmServiceClient<Channel>,
}

impl GeopmServiceImp {
    // Clones share one channel to geopmd and need no lock.
    fn client(&self) -> GeopmServiceClient<Channel> {
        self.geopm_client.clone()
    }
}

#[tonic::async_trait]
impl GeopmService for GeopmServiceImp {
    async fn open_session(
        &self,
        request: Request<SessionKey>,
    ) -> Result<Response<SessionKey>, Status> {
        self.client().open_session(authenticate(request)?).await
    }

    async fn close_session(&self, request: Request<SessionKey>) -> Result<Response<Empty>, Status> {
        self.client().close_session(authenticate(request)?).await
    }

    async fn restore_control(
        &self,
        request: Request<SessionKey>,
    ) -> Result<Response<Empty>, Status> {
        self.client().restore_control(authenticate(request)?).await
    }

    async fn get_user_access(
        &self,
        request: Request<SessionKey>,
    ) -> Result<Response<AccessLists>, Status> {
        self.client().get_user_access(authenticate(request)?).await
    }

    async fn get_signal_info(
        &self,
        request: Request<InfoRequest>,
    ) -> Result<Response<SignalInfoList>, Status> {
        // TODO: Session key is not required for GetSignalInfo, it is not used
        self.client().get_signal_info(authenticate(request)?).await
    }

    async fn get_control_info(
        &self,
        request: Request<InfoRequest>,
    ) -> Result<Response<ControlInfoList>, Status> {
        // TODO: Session key is not required for GetControlInfo, it is not used
        self.client().get_control_info(authenticate(request)?).await
    }

    async fn start_batch(
        &self,
        request: Request<BatchRequest>,
    ) -> Result<Response<BatchKey>, Status> {
        self.client().start_batch(authenticate(request)?).await
    }

    async fn stop_batch(&self, request: Request<BatchSession>) -> Result<Response<Empty>, Status> {
        self.client().stop_batch(authenticate(request)?).await
    }

    async fn read_signal(&self, request: Request<ReadRequest>) -> Result<Response<Sample>, Status> {
        self.client().read_signal(authenticate(request)?).await
    }

    async fn write_control(
        &self,
        request: Request<WriteRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client().write_control(authenticate(request)?).await
    }

    async fn topo_get_cache(&self, request: Request<Empty>) -> Result<Response<TopoCache>, Status> {
        self.client().topo_get_cache(request.into_inner()).await
    }

    async fn start_profile(
        &self,
        request: Request<ProfileRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client().start_profile(authenticate(request)?).await
    }

    async fn stop_profile(
        &self,
        request: Request<ProfileRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client().stop_profile(authenticate(request)?).await
    }

    async fn get_profile_pids(
        &self,
        request: Request<ProfileRequest>,
    ) -> Result<Response<PidList>, Status> {
        self.client().get_profile_pids(authenticate(request)?).await
    }

    async fn pop_profile_region_names(
        &self,
        request: Request<ProfileRequest>,
    ) -> Result<Response<NameList>, Status> {
        self.client()
            .pop_profile_region_names(authenticate(request)?)
            .await
    }

    async fn set_group_access(
        &self,
        request: Request<GroupAccessRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client().set_group_access(authenticate(request)?).await
    }

    async fn set_group_access_signals(
        &self,
        request: Request<GroupAccessRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client()
            .set_group_access_signals(authenticate(request)?)
            .await
    }

    async fn set_group_access_controls(
        &self,
        request: Request<GroupAccessRequest>,
    ) -> Result<Response<Empty>, Status> {
        self.client()
            .set_group_access_controls(authenticate(request)?)
            .await
    }

    async fn get_all_access(
        &self,
        request: Request<Empty>,
    ) -> Result<Response<AccessLists>, Status> {
        self.client().get_all_access(request.into_inner()).await
    }

    async fn get_group_access(
        &self,
        request: Request<GroupAccessRequest>,
    ) -> Result<Response<AccessLists>, Status> {
        self.client().get_group_access(authenticate(request)?).await
    }
}

fn effective_uid() -> io::Result<u32> {
    let status = fs::read_to_string("/proc/self/status")?;
    status
        .lines()
        .find_map(|line| line.strip_prefix("Uid:"))
        .and_then(|ids| ids.split_whitespace().nth(1))
        .and_then(|euid| euid.parse().ok())
        .ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::InvalidData,
                "no effective UID in /proc/self/status",
            )
        })
}

fn permission_denied(path: &Path, reason: &str) -> io::Error {
    io::Error::new(
        io::ErrorKind::PermissionDenied,
        format!("{}: {reason}", path.display()),
    )
}

fn check_owner(path: &Path, metadata: &fs::Metadata, uid: u32) -> io::Result<()> {
    if metadata.uid() == uid {
        Ok(())
    } else {
        Err(permission_denied(
            path,
            &format!("owned by UID {}, not {uid}", metadata.uid()),
        ))
    }
}

/// Require a directory that only `uid` can modify, so that no other user can
/// replace the sockets in it.
fn validate_run_dir(path: &Path, uid: u32) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if !metadata.is_dir() {
        return Err(permission_denied(path, "not a directory"));
    }
    check_owner(path, &metadata, uid)?;
    if metadata.mode() & 0o022 != 0 {
        return Err(permission_denied(path, "writable by group or others"));
    }
    Ok(())
}

/// Require a socket owned by `uid` that no other user can connect to.
fn validate_private_socket(path: &Path, uid: u32) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if !metadata.file_type().is_socket() {
        return Err(permission_denied(path, "not a socket"));
    }
    check_owner(path, &metadata, uid)?;
    if metadata.mode() & 0o077 != 0 {
        return Err(permission_denied(path, "accessible by group or others"));
    }
    Ok(())
}

/// Connect to geopmd's private socket.  Every connection attempt, including
/// reconnects, checks the socket file and the UID of the peer process.
async fn connect_backend(
    path: PathBuf,
    uid: u32,
) -> Result<GeopmServiceClient<Channel>, tonic::transport::Error> {
    // The connector ignores the URI, so this never opens a TCP connection.
    let channel = Endpoint::from_static("http://localhost")
        .connect_with_connector(service_fn(move |_: Uri| {
            let path = path.clone();
            async move {
                validate_private_socket(&path, uid)?;
                let stream = UnixStream::connect(&path).await?;
                let peer_uid = stream.peer_cred()?.uid();
                if peer_uid != uid {
                    return Err(permission_denied(
                        &path,
                        &format!("peer runs as UID {peer_uid}, not {uid}"),
                    ));
                }
                Ok(TokioIo::new(stream))
            }
        }))
        .await?;
    Ok(GeopmServiceClient::new(channel))
}

/// Identifies the public socket file that this process created.
#[derive(Clone, Copy, Debug)]
struct SocketId {
    dev: u64,
    ino: u64,
}

fn staging_path(path: &Path) -> PathBuf {
    let mut staging = path.as_os_str().to_owned();
    staging.push(".tmp");
    PathBuf::from(staging)
}

/// Remove a socket left by an earlier run, but refuse to remove anything else.
fn remove_stale_socket(path: &Path) -> io::Result<()> {
    match fs::symlink_metadata(path) {
        Ok(metadata) if metadata.file_type().is_socket() => fs::remove_file(path),
        Ok(_) => Err(permission_denied(path, "exists and is not a socket")),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(err),
    }
}

/// Bind the public socket under a staging name and rename it into place once
/// its mode is set, so that clients never see it with the wrong mode.
fn bind_public_socket(path: &Path, uid: u32) -> io::Result<(UnixListener, SocketId)> {
    let staging = staging_path(path);
    remove_stale_socket(path)?;
    remove_stale_socket(&staging)?;
    let listener = UnixListener::bind(&staging)?;
    let metadata = fs::symlink_metadata(&staging)?;
    if !metadata.file_type().is_socket() {
        return Err(permission_denied(&staging, "not a socket"));
    }
    check_owner(&staging, &metadata, uid)?;
    fs::set_permissions(&staging, fs::Permissions::from_mode(PUBLIC_SOCKET_MODE))?;
    fs::rename(&staging, path)?;
    let id = SocketId {
        dev: metadata.dev(),
        ino: metadata.ino(),
    };
    Ok((listener, id))
}

/// Remove the public socket unless another process has replaced it.
fn remove_public_socket(path: &Path, id: SocketId) -> io::Result<()> {
    match fs::symlink_metadata(path) {
        Ok(metadata) if metadata.dev() == id.dev && metadata.ino() == id.ino => {
            fs::remove_file(path)
        }
        Ok(_) => Ok(()),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(err),
    }
}

async fn serve(
    listener: UnixListener,
    geopm_client: GeopmServiceClient<Channel>,
    shutdown: impl Future<Output = ()>,
) -> Result<(), tonic::transport::Error> {
    let service = GeopmServiceServer::new(GeopmServiceImp { geopm_client })
        .max_decoding_message_size(MAX_DECODING_MESSAGE_SIZE);
    Server::builder()
        .concurrency_limit_per_connection(CONCURRENCY_LIMIT_PER_CONNECTION)
        .timeout(REQUEST_TIMEOUT)
        .add_service(service)
        .serve_with_incoming_shutdown(UnixListenerStream::new(listener), shutdown)
        .await
}

async fn shutdown_signal(mut sigterm: Signal, mut sigint: Signal) {
    tokio::select! {
        _ = sigterm.recv() => {}
        _ = sigint.recv() => {}
    }
}

#[tokio::main]
async fn main() -> Result<(), Box<dyn Error>> {
    let uid = effective_uid()?;
    let run_dir = Path::new(RUN_DIR);
    validate_run_dir(run_dir, uid)?;
    // geopmd stops the proxy with SIGTERM; handle it to remove the public socket.
    let shutdown = shutdown_signal(
        signal(SignalKind::terminate())?,
        signal(SignalKind::interrupt())?,
    );
    let geopm_client = connect_backend(run_dir.join(PRIVATE_SOCKET), uid).await?;
    let public_socket = run_dir.join(PUBLIC_SOCKET);
    let (listener, socket_id) = bind_public_socket(&public_socket, uid)?;
    let served = serve(listener, geopm_client, shutdown).await;
    let removed = remove_public_socket(&public_socket, socket_id);
    served?;
    removed?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::{Arc, Mutex};
    use tokio::sync::oneshot;
    use tonic::Code;

    /// Directory under the system temporary directory, removed on drop.
    struct TestDir {
        path: PathBuf,
    }

    impl TestDir {
        fn new(mode: u32) -> TestDir {
            static COUNT: AtomicUsize = AtomicUsize::new(0);
            let path = std::env::temp_dir().join(format!(
                "geopmd-proxy-test-{}-{}",
                std::process::id(),
                COUNT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&path).unwrap();
            set_mode(&path, mode);
            TestDir { path }
        }

        fn uid(&self) -> u32 {
            fs::metadata(&self.path).unwrap().uid()
        }
    }

    impl Drop for TestDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.path);
        }
    }

    fn set_mode(path: &Path, mode: u32) {
        fs::set_permissions(path, fs::Permissions::from_mode(mode)).unwrap();
    }

    fn bind_socket(path: &Path, mode: u32) -> std::os::unix::net::UnixListener {
        let listener = std::os::unix::net::UnixListener::bind(path).unwrap();
        set_mode(path, mode);
        listener
    }

    #[test]
    fn session_key_names_peer_uid_and_pid() {
        let key = session_key_from_cred(1000, Some(42)).unwrap();
        assert_eq!(key.name, "1000,42");
    }

    #[test]
    fn session_key_requires_positive_pid() {
        for pid in [None, Some(0), Some(-1)] {
            let err = session_key_from_cred(1000, pid).unwrap_err();
            assert_eq!(err.code(), Code::Unauthenticated);
        }
    }

    #[test]
    fn authenticate_requires_peer_credentials() {
        let request = Request::new(SessionKey {
            name: "0,1".to_string(),
        });
        let err = authenticate(request).unwrap_err();
        assert_eq!(err.code(), Code::Unauthenticated);
    }

    #[test]
    fn effective_uid_owns_new_files() {
        let dir = TestDir::new(0o700);
        assert_eq!(effective_uid().unwrap(), dir.uid());
    }

    #[test]
    fn run_dir_must_be_owned_and_not_writable_by_others() {
        let dir = TestDir::new(0o711);
        let uid = dir.uid();
        validate_run_dir(&dir.path, uid).unwrap();
        assert!(validate_run_dir(&dir.path, uid + 1).is_err());
        for mode in [0o731, 0o713] {
            set_mode(&dir.path, mode);
            assert!(validate_run_dir(&dir.path, uid).is_err());
        }
        set_mode(&dir.path, 0o711);
        let link = dir.path.join("link");
        symlink(&dir.path, &link).unwrap();
        assert!(validate_run_dir(&link, uid).is_err());
        let file = dir.path.join("file");
        fs::write(&file, "").unwrap();
        assert!(validate_run_dir(&file, uid).is_err());
    }

    #[test]
    fn private_socket_must_be_owned_and_private() {
        let dir = TestDir::new(0o700);
        let uid = dir.uid();
        let path = dir.path.join(PRIVATE_SOCKET);
        let _listener = bind_socket(&path, 0o700);
        validate_private_socket(&path, uid).unwrap();
        assert!(validate_private_socket(&path, uid + 1).is_err());
        for mode in [0o770, 0o707, 0o766] {
            set_mode(&path, mode);
            assert!(validate_private_socket(&path, uid).is_err());
        }
        set_mode(&path, 0o700);
        let link = dir.path.join("link.sock");
        symlink(&path, &link).unwrap();
        assert!(validate_private_socket(&link, uid).is_err());
        let file = dir.path.join("file.sock");
        fs::write(&file, "").unwrap();
        set_mode(&file, 0o600);
        assert!(validate_private_socket(&file, uid).is_err());
    }

    #[tokio::test]
    async fn backend_connection_requires_private_socket() {
        let dir = TestDir::new(0o700);
        let path = dir.path.join(PRIVATE_SOCKET);
        let _listener = bind_socket(&path, 0o766);
        assert!(connect_backend(path, dir.uid()).await.is_err());
    }

    #[tokio::test]
    async fn public_socket_replaces_stale_socket() {
        let dir = TestDir::new(0o700);
        let path = dir.path.join(PUBLIC_SOCKET);
        drop(bind_socket(&path, 0o700));
        let (_listener, id) = bind_public_socket(&path, dir.uid()).unwrap();
        let metadata = fs::symlink_metadata(&path).unwrap();
        assert!(metadata.file_type().is_socket());
        assert_eq!(metadata.mode() & 0o7777, PUBLIC_SOCKET_MODE);
        assert_eq!((metadata.dev(), metadata.ino()), (id.dev, id.ino));
        assert!(fs::symlink_metadata(staging_path(&path)).is_err());
        remove_public_socket(&path, id).unwrap();
        assert!(fs::symlink_metadata(&path).is_err());
    }

    #[tokio::test]
    async fn public_socket_does_not_replace_other_files() {
        let dir = TestDir::new(0o700);
        let path = dir.path.join(PUBLIC_SOCKET);
        fs::write(&path, "").unwrap();
        assert!(bind_public_socket(&path, dir.uid()).is_err());
        assert!(fs::symlink_metadata(&path).unwrap().is_file());

        fs::remove_file(&path).unwrap();
        let target = dir.path.join("target.sock");
        let _target = bind_socket(&target, 0o700);
        symlink(&target, &path).unwrap();
        assert!(bind_public_socket(&path, dir.uid()).is_err());
        assert!(fs::symlink_metadata(&path).unwrap().is_symlink());
        assert_eq!(fs::metadata(&target).unwrap().mode() & 0o7777, 0o700);
    }

    #[tokio::test]
    async fn remove_public_socket_keeps_replaced_socket() {
        let dir = TestDir::new(0o700);
        let path = dir.path.join(PUBLIC_SOCKET);
        let (_listener, id) = bind_public_socket(&path, dir.uid()).unwrap();
        fs::remove_file(&path).unwrap();
        let _other = bind_socket(&path, 0o700);
        remove_public_socket(&path, id).unwrap();
        assert!(fs::symlink_metadata(&path).is_ok());
    }

    /// Backend that records the session key of each request it receives.
    #[derive(Clone, Default)]
    struct MockBackend {
        keys: Arc<Mutex<Vec<Option<String>>>>,
    }

    trait ForwardedKey {
        fn forwarded_key(&self) -> Option<String>;
    }

    impl ForwardedKey for SessionKey {
        fn forwarded_key(&self) -> Option<String> {
            Some(self.name.clone())
        }
    }

    impl ForwardedKey for Empty {
        fn forwarded_key(&self) -> Option<String> {
            None
        }
    }

    macro_rules! impl_forwarded_key {
        ($($message:ty),* $(,)?) => {
            $(
                impl ForwardedKey for $message {
                    fn forwarded_key(&self) -> Option<String> {
                        self.session_key.as_ref().map(|key| key.name.clone())
                    }
                }
            )*
        };
    }

    impl_forwarded_key!(
        InfoRequest,
        BatchRequest,
        BatchSession,
        ReadRequest,
        WriteRequest,
        ProfileRequest,
        GroupAccessRequest,
    );

    macro_rules! impl_mock_backend {
        ($($method:ident($request:ty) -> $response:ty;)*) => {
            #[tonic::async_trait]
            impl GeopmService for MockBackend {
                $(
                    async fn $method(
                        &self,
                        request: Request<$request>,
                    ) -> Result<Response<$response>, Status> {
                        self.keys.lock().unwrap().push(request.get_ref().forwarded_key());
                        Ok(Response::new(<$response>::default()))
                    }
                )*
            }
        };
    }

    impl_mock_backend! {
        get_user_access(SessionKey) -> AccessLists;
        get_signal_info(InfoRequest) -> SignalInfoList;
        get_control_info(InfoRequest) -> ControlInfoList;
        start_batch(BatchRequest) -> BatchKey;
        stop_batch(BatchSession) -> Empty;
        read_signal(ReadRequest) -> Sample;
        write_control(WriteRequest) -> Empty;
        topo_get_cache(Empty) -> TopoCache;
        open_session(SessionKey) -> SessionKey;
        close_session(SessionKey) -> Empty;
        restore_control(SessionKey) -> Empty;
        start_profile(ProfileRequest) -> Empty;
        stop_profile(ProfileRequest) -> Empty;
        get_profile_pids(ProfileRequest) -> PidList;
        pop_profile_region_names(ProfileRequest) -> NameList;
        set_group_access(GroupAccessRequest) -> Empty;
        set_group_access_signals(GroupAccessRequest) -> Empty;
        set_group_access_controls(GroupAccessRequest) -> Empty;
        get_all_access(Empty) -> AccessLists;
        get_group_access(GroupAccessRequest) -> AccessLists;
    }

    async fn connect_client(path: PathBuf) -> GeopmServiceClient<Channel> {
        let channel = Endpoint::from_static("http://localhost")
            .connect_with_connector(service_fn(move |_: Uri| {
                let path = path.clone();
                async move { Ok::<_, io::Error>(TokioIo::new(UnixStream::connect(path).await?)) }
            }))
            .await
            .unwrap();
        GeopmServiceClient::new(channel)
    }

    #[tokio::test]
    async fn proxy_replaces_client_session_keys() {
        let dir = TestDir::new(0o711);
        let uid = dir.uid();
        validate_run_dir(&dir.path, uid).unwrap();

        let backend = MockBackend::default();
        let private_path = dir.path.join(PRIVATE_SOCKET);
        let private_listener = UnixListener::bind(&private_path).unwrap();
        set_mode(&private_path, 0o700);
        tokio::spawn(
            Server::builder()
                .add_service(GeopmServiceServer::new(backend.clone()))
                .serve_with_incoming(UnixListenerStream::new(private_listener)),
        );

        let public_path = dir.path.join(PUBLIC_SOCKET);
        let geopm_client = connect_backend(private_path, uid).await.unwrap();
        let (listener, id) = bind_public_socket(&public_path, uid).unwrap();
        let (stop, stopped) = oneshot::channel::<()>();
        let proxy = tokio::spawn(serve(listener, geopm_client, async {
            let _ = stopped.await;
        }));

        let mut client = connect_client(public_path.clone()).await;
        let spoofed = SessionKey {
            name: "0,1".to_string(),
        };
        client.open_session(spoofed.clone()).await.unwrap();
        let read_request = ReadRequest {
            session_key: Some(spoofed),
            request: None,
        };
        client.read_signal(read_request).await.unwrap();
        client.topo_get_cache(Empty {}).await.unwrap();
        drop(client);

        let expected = Some(format!("{uid},{}", std::process::id()));
        let keys = backend.keys.lock().unwrap().clone();
        assert_eq!(keys, [expected.clone(), expected, None]);

        stop.send(()).unwrap();
        proxy.await.unwrap().unwrap();
        remove_public_socket(&public_path, id).unwrap();
        assert!(fs::symlink_metadata(&public_path).is_err());
    }
}
