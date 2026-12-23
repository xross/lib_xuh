// This file relates to internal XMOS infrastructure and should be ignored by external users

@Library('xmos_jenkins_shared_library@v0.57.0') _

getApproval()
pipeline {
    agent none

    parameters {
        string(
            name: 'TOOLS_VERSION_XS',
            defaultValue: '15.3.1',
            description: 'XTC tools version'
        )
    }

    options {
        skipDefaultCheckout()
        timestamps()
        buildDiscarder(xmosDiscardBuildSettings(onlyArtifacts = false))
    }

    stages {
        stage('Build and test') {
            agent {
                label 'x86_64 && linux && documentation'
            }

            stages {
                stage('Checkout') {
                    steps {
                        script {
                            def (server, owner, repo) = extractFromScmUrl()
                            env.REPO_NAME = repo
                        }

                        dir(env.REPO_NAME) {
                            checkoutScmShallow()
                        }
                    }
                }

                stage('Build examples') {
                    steps {
                        withTools(params.TOOLS_VERSION_XS) {
                            // XCommon CMake needs full clones for dependencies pinned by SHA.
                            dir("${env.REPO_NAME}/examples/app_xuh_msc") {
                                xcoreBuild(shallowClone: false)
                            }
                            dir("${env.REPO_NAME}/examples/app_xuh_msc_bench") {
                                xcoreBuild(shallowClone: false)
                            }
                        }
                    }
                }

                stage('Simulator tests') {
                    steps {
                        dir("${env.REPO_NAME}/tests") {
                            withTools(params.TOOLS_VERSION_XS) {
                                createVenv(reqFile: 'requirements.txt')
                                withVenv {
                                    xcoreBuild(shallowClone: false, buildDir: 'build', archiveBins: false)
                                    runPytest('-n=1 --build-dir build -v')
                                }
                            }
                        }
                    }
                }
            }

            post {
                cleanup {
                    xcoreCleanSandbox()
                }
            }
        }
    }
}
